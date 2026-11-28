/*
 * ffmpeg-tee: denpa が呼ぶ ffmpeg の前に挟む複写ラッパー (診断用)。
 *
 * 本物の ffmpeg を子プロセスとして起動し、標準入出力と標準エラー出力を
 * そのまま素通しする。引数に "pipe:1" を含む呼び出し (ライブのエンコード)
 * のときだけ、標準出力のバイト列を /tmp/live-capture-<pid>.bin に複写する
 * (上限 8 MiB。それ以降は複写だけ止め、素通しは続ける)。
 *
 * 字幕用の fd 3 はラッパーでは読み書きしない。fork のあと親側では閉じ、
 * 書き手が子プロセスだけになるようにする (親が持ち続けると、子が終わっても
 * パイプが閉じず、サーバー側の字幕読み取りが終わらなくなる)。
 *
 * サーバーから受けたシグナル (SIGTERM/SIGINT/SIGHUP) は子へ転送する。
 * 親が先に死んだ場合は、子の標準入力・標準出力のパイプが閉じることで
 * 子も自然に終わる。
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#define REAL_FFMPEG "/usr/local/bin/ffmpeg"
#define CAP_LIMIT (8u * 1024u * 1024u)
#define BUF_SIZE 65536

static pid_t child_pid = -1;

static void forward_signal(int sig) {
  if (child_pid > 0) kill(child_pid, sig);
}

static int set_nonblock(int fd) {
  int flags = fcntl(fd, F_GETFL, 0);
  if (flags < 0) return -1;
  return fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

/* 1 方向分の転送状態 */
struct lane {
  int src;          /* 読み元 (-1 で無効) */
  int dst;          /* 書き先 (-1 で無効) */
  int cap_fd;       /* 複写先 (-1 で複写なし) */
  unsigned cap_left;
  char buf[BUF_SIZE];
  size_t len;       /* buf に溜まっている量 */
  bool src_eof;
  bool dst_closed;
  /*
   * 先頭の印字除去 (ライブの出力だけ)。NVIDIA のライブラリはエンコーダを
   * 開くときに "Opening in BLOCKING MODE" などを stdout へ印字する。
   * stdout がそのまま fMP4 のパイプ (pipe:1) だと、印字がストリームの
   * 先頭に混ざって受け手が箱を読めなくなる。最初の ftyp の箱が来るまで
   * バイトを溜め、箱より前を捨ててから流し始める。見つからなければ
   * (上限まで溜まったら) そのまま流す
   */
  bool gate;
  bool gate_done;
};

/* buf の中に ftyp の箱の頭 (大きさ 4 バイト + "ftyp") があれば、その位置を返す */
static long find_ftyp(const char *buf, size_t len) {
  if (len < 12) return -1;
  for (size_t i = 0; i + 12 <= len; i++) {
    if (memcmp(buf + i + 4, "ftyp", 4) != 0) continue;
    unsigned size = ((unsigned char)buf[i] << 24) | ((unsigned char)buf[i + 1] << 16) |
                    ((unsigned char)buf[i + 2] << 8) | (unsigned char)buf[i + 3];
    if (size < 16 || size > 512) continue;
    /* メジャーブランドは印字できる文字の並びのはず */
    int ok = 1;
    for (int k = 0; k < 4; k++) {
      unsigned char c = (unsigned char)buf[i + 8 + k];
      if (c < 0x20 || c > 0x7e) { ok = 0; break; }
    }
    if (ok) return (long)i;
  }
  return -1;
}

static void lane_flush(struct lane *l) {
  while (l->len > 0 && !l->dst_closed) {
    ssize_t n = write(l->dst, l->buf, l->len);
    if (n > 0) {
      if (l->cap_fd >= 0 && l->cap_left > 0) {
        size_t c = (size_t)n < l->cap_left ? (size_t)n : l->cap_left;
        ssize_t w = write(l->cap_fd, l->buf, c);
        (void)w;
        l->cap_left -= (unsigned)c;
        if (l->cap_left == 0) {
          close(l->cap_fd);
          l->cap_fd = -1;
        }
      }
      memmove(l->buf, l->buf + n, l->len - (size_t)n);
      l->len -= (size_t)n;
    } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
      return;
    } else {
      /* 書き先が閉じた (EPIPE 等)。この方向は打ち切る */
      l->dst_closed = true;
      l->len = 0;
      return;
    }
  }
}

static void lane_fill(struct lane *l) {
  if (l->src_eof || l->len >= BUF_SIZE) return;
  ssize_t n = read(l->src, l->buf + l->len, BUF_SIZE - l->len);
  if (n > 0) {
    l->len += (size_t)n;
  } else if (n == 0) {
    l->src_eof = true;
  } else if (errno != EAGAIN && errno != EWOULDBLOCK) {
    l->src_eof = true;
  }
}

int main(int argc, char **argv) {
  /* ライブのエンコードかどうか (引数に pipe:1 があるか) */
  bool capture = false;
  for (int i = 1; i < argc; i++)
    if (strcmp(argv[i], "pipe:1") == 0) capture = true;

  /* 本物の ffmpeg の場所 (試験のときだけ環境変数で差し替える) */
  const char *real = getenv("FFMPEG_REAL");
  if (real == NULL || real[0] == '\0') real = REAL_FFMPEG;

  int in_pipe[2], out_pipe[2], err_pipe[2];
  if (pipe(in_pipe) || pipe(out_pipe) || pipe(err_pipe)) return 127;

  child_pid = fork();
  if (child_pid < 0) return 127;

  if (child_pid == 0) {
    /* 子: パイプを 0/1/2 に付け替えて本物を exec する。fd 3 はそのまま引き継ぐ */
    dup2(in_pipe[0], STDIN_FILENO);
    dup2(out_pipe[1], STDOUT_FILENO);
    dup2(err_pipe[1], STDERR_FILENO);
    close(in_pipe[0]); close(in_pipe[1]);
    close(out_pipe[0]); close(out_pipe[1]);
    close(err_pipe[0]); close(err_pipe[1]);
    argv[0] = (char *)real;
    execv(real, argv);
    _exit(127);
  }

  /* 親: 子側の端を閉じる。fd 3 も親では閉じる (書き手は子だけにする) */
  close(in_pipe[0]);
  close(out_pipe[1]);
  close(err_pipe[1]);
  if (fcntl(3, F_GETFD) >= 0) close(3);

  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = forward_signal;
  sigaction(SIGTERM, &sa, NULL);
  sigaction(SIGINT, &sa, NULL);
  sigaction(SIGHUP, &sa, NULL);
  signal(SIGPIPE, SIG_IGN);

  int cap_fd = -1;
  if (capture) {
    char path[128];
    snprintf(path, sizeof(path), "/tmp/live-capture-%d.bin", (int)getpid());
    cap_fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  }

  struct lane lanes[3];
  memset(lanes, 0, sizeof(lanes));
  /* 0: 自分の stdin -> 子の stdin */
  lanes[0].src = STDIN_FILENO; lanes[0].dst = in_pipe[1];
  lanes[0].cap_fd = -1; lanes[0].dst_closed = false;
  /* 1: 子の stdout -> 自分の stdout (+複写)。ライブの出力は先頭の印字除去もする */
  lanes[1].src = out_pipe[0]; lanes[1].dst = STDOUT_FILENO;
  lanes[1].cap_fd = cap_fd; lanes[1].cap_left = CAP_LIMIT;
  lanes[1].gate = capture; lanes[1].gate_done = !capture;
  /* 2: 子の stderr -> 自分の stderr */
  lanes[2].src = err_pipe[0]; lanes[2].dst = STDERR_FILENO;
  lanes[2].cap_fd = -1;

  for (int i = 0; i < 3; i++) {
    set_nonblock(lanes[i].src);
    set_nonblock(lanes[i].dst);
  }

  int status = 0;
  bool child_done = false;
  for (;;) {
    /* 子の終了を拾う */
    if (!child_done) {
      pid_t w = waitpid(child_pid, &status, WNOHANG);
      if (w == child_pid) child_done = true;
    }

    /* 出力が両方とも EOF なら終わり (子の終了も確認済みにする) */
    bool out_done = lanes[1].src_eof && lanes[1].len == 0;
    bool err_done = lanes[2].src_eof && lanes[2].len == 0;
    if (out_done && err_done) {
      if (!child_done) {
        waitpid(child_pid, &status, 0);
        child_done = true;
      }
      break;
    }

    /*
     * 読み書きを 1 回の poll でまとめて待つ (方向ごとに fd を 2 つ使う)。
     * 分けて待つと、片方の待ち時間のあいだ他方が止まり、実時間の流れを
     * 刻んでしまう (初版は 200ms 刻みになり約 440KB/s しか出なかった)
     */
    struct pollfd pf[6];
    for (int i = 0; i < 6; i++) {
      pf[i].fd = -1;
      pf[i].events = 0;
      pf[i].revents = 0;
    }
    for (int i = 0; i < 3; i++) {
      bool want_read = !lanes[i].src_eof && lanes[i].len < BUF_SIZE &&
                       !(i == 0 && child_done);
      if (want_read) {
        pf[2 * i].fd = lanes[i].src;
        pf[2 * i].events = POLLIN;
      }
      bool want_write = lanes[i].len > 0 && !lanes[i].dst_closed &&
                        (i != 1 || lanes[1].gate_done);
      if (want_write) {
        pf[2 * i + 1].fd = lanes[i].dst;
        pf[2 * i + 1].events = POLLOUT;
      }
    }
    poll(pf, 6, 50);

    for (int i = 0; i < 3; i++)
      if (pf[2 * i].revents & (POLLIN | POLLHUP | POLLERR)) lane_fill(&lanes[i]);

    /* 印字除去の判定: ftyp の箱が見つかれば、それより前を捨てて流し始める。
       バッファが満杯になっても見つからない、または入力が尽きたら諦めてそのまま流す */
    if (lanes[1].gate && !lanes[1].gate_done) {
      long at = find_ftyp(lanes[1].buf, lanes[1].len);
      if (at > 0) {
        memmove(lanes[1].buf, lanes[1].buf + at, lanes[1].len - (size_t)at);
        lanes[1].len -= (size_t)at;
        lanes[1].gate_done = true;
      } else if (at == 0) {
        lanes[1].gate_done = true;
      } else if (lanes[1].len >= BUF_SIZE || lanes[1].src_eof) {
        lanes[1].gate_done = true;
      }
    }
    for (int i = 0; i < 3; i++)
      if (pf[2 * i + 1].revents & (POLLOUT | POLLERR | POLLHUP)) lane_flush(&lanes[i]);
    /* poll の合図が無くても、溜まっていて書ける相手にはその場で流す */
    for (int i = 0; i < 3; i++)
      if (lanes[i].len > 0 && !lanes[i].dst_closed &&
          (i != 1 || lanes[1].gate_done) && pf[2 * i + 1].fd < 0)
        lane_flush(&lanes[i]);

    /* stdin が尽きて送り終えたら、子の stdin を閉じる */
    if (lanes[0].src_eof && lanes[0].len == 0 && !lanes[0].dst_closed) {
      close(lanes[0].dst);
      lanes[0].dst_closed = true;
    }
    /* 子が終わったら入力方向は破棄する */
    if (child_done && !lanes[0].dst_closed) {
      close(lanes[0].dst);
      lanes[0].dst_closed = true;
      lanes[0].len = 0;
      lanes[0].src_eof = true;
    }
  }

  if (cap_fd >= 0) close(cap_fd);
  if (WIFEXITED(status)) return WEXITSTATUS(status);
  if (WIFSIGNALED(status)) {
    signal(WTERMSIG(status), SIG_DFL);
    raise(WTERMSIG(status));
  }
  return 127;
}
