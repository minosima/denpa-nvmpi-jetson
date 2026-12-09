/*
 * ffprobe-strip: denpa が呼ぶ ffprobe の前に挟む除去ラッパー。
 *
 * 本物の ffprobe を子プロセスとして起動し、標準入出力と標準エラー出力を
 * 中継する。標準出力のバイト列からだけ、NVIDIA の閉じたライブラリ
 * (libv4l2_nvvideocodec.so) がデバイスを開くときに印字する
 * "Opening in BLOCKING MODE " (末尾の空白込み 25 バイト。実際は直後に
 * 改行が付いて割り込む) を取り除く。この印字が ffprobe の JSON 出力の
 * 途中に割り込むと、denpa の probeLiveAudio などが JSON を読めず、
 * 音声の除外などが黙って無効になる (Issue #3618。作者からは denpa 側では
 * 読み飛ばさないので、こちらで直す前提とされた)。
 *
 * 除去はストリームの状態機械で行う。リテラルの接頭辞になりうるバイト列は
 * 最大 24 バイトまで保留するので、読み取りの塊の境界をまたいで現れても
 * 拾える。完全一致したときだけ捨て、直後の改行が 1 つあればそれも捨てる。
 * 入力が尽きたときに保留中の接頭辞が残っていたら、それは印字ではなく
 * データとしてそのまま流す (部分一致を理由にデータを落とさない)。
 * それ以外のバイトは一切変えない。標準エラー出力は最初から対象外。
 *
 * 字幕用の fd 3 はラッパーでは読み書きしない。fork のあと親側では閉じ、
 * 書き手が子プロセスだけになるようにする (ffmpeg-tee と同じ)。
 *
 * サーバーから受けたシグナル (SIGTERM/SIGINT/SIGHUP) は子へ転送する。
 * 親が先に死んだ場合は、子の標準入力・標準出力のパイプが閉じることで
 * 子も自然に終わる。子の終了コードはそのまま返し、子がシグナルで
 * 死んだら同じシグナルで自分も死ぬ (ffmpeg-tee と同じ規則)。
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

#define REAL_FFPROBE "/usr/local/bin/ffprobe"
#define BUF_SIZE 65536
/* フィルタの保留分 (最大 24 バイト) が落ちてくる余地 */
#define BUF_CAP (BUF_SIZE + 32)

/* 取り除く印字 (末尾の空白込み) */
static const char LITERAL[] = "Opening in BLOCKING MODE ";
#define LIT_LEN (sizeof(LITERAL) - 1) /* 25 */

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
  char buf[BUF_CAP];
  size_t len;       /* buf に溜まっている量 */
  bool src_eof;
  bool dst_closed;
  /* stdout レーンだけの除去フィルタの状態 */
  bool filter;
  size_t match;     /* 保留中の接頭辞の長さ (保留分は LITERAL の先頭と同内容) */
  bool after_match; /* 完全一致の直後。次の 1 バイトが改行ならそれも捨てる */
};

/*
 * フィルタを通した 1 バイトの処理。出すべきバイトは out に最大 25 バイト
 * 返る (保留分が落ちてくるとき)。戻り値は out の長さ。
 */
static size_t filter_byte(struct lane *l, unsigned char c, char *out) {
  if (l->after_match) {
    l->after_match = false;
    if (c == '\n') return 0; /* 印字に付いてきた改行も捨てる */
    /* 改行でなければ、そのバイトから通常の照合に戻る */
  }
  /*
   * 候補は「保留中の接頭辞 + c」。候補の接尾辞のうちリテラルの接頭辞に
   * なる最長のものだけを残し、落ちた分をデータとして出す。候補の長さは
   * 最大 25 なので、そのまま総当たりで確かめる。
   */
  char cand[LIT_LEN];
  size_t clen = l->match + 1;
  memcpy(cand, LITERAL, l->match);
  cand[l->match] = (char)c;
  if (clen == LIT_LEN && memcmp(cand, LITERAL, LIT_LEN) == 0) {
    /* 完全一致。全部捨てて、直後の改行に備える */
    l->match = 0;
    l->after_match = true;
    return 0;
  }
  size_t keep = 0;
  size_t maxk = clen < LIT_LEN ? clen : LIT_LEN - 1;
  for (size_t k = maxk; k >= 1; k--) {
    if (memcmp(cand + (clen - k), LITERAL, k) == 0) {
      keep = k;
      break;
    }
  }
  size_t emit = clen - keep;
  memcpy(out, cand, emit);
  l->match = keep;
  return emit;
}

/* 入力が尽きたときに保留中の接頭辞をデータとして流す */
static size_t filter_flush(struct lane *l, char *out) {
  if (l->match == 0) return 0;
  size_t n = l->match;
  memcpy(out, LITERAL, n);
  l->match = 0;
  return n;
}

static void lane_flush(struct lane *l) {
  while (l->len > 0 && !l->dst_closed) {
    ssize_t n = write(l->dst, l->buf, l->len);
    if (n > 0) {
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
  if (!l->filter) {
    ssize_t n = read(l->src, l->buf + l->len, BUF_SIZE - l->len);
    if (n > 0) {
      l->len += (size_t)n;
    } else if (n == 0) {
      l->src_eof = true;
    } else if (errno != EAGAIN && errno != EWOULDBLOCK) {
      l->src_eof = true;
    }
    return;
  }
  /* フィルタ付き: 生の塊を読んでから、1 バイトずつ通して buf に溜める。
     通した結果は生より増えないので、空きのぶんだけ読めば溢れない */
  char raw[BUF_SIZE];
  size_t room = BUF_SIZE - l->len;
  if (room > sizeof(raw)) room = sizeof(raw);
  ssize_t n = read(l->src, raw, room);
  if (n > 0) {
    for (ssize_t i = 0; i < n; i++) {
      char out[LIT_LEN];
      size_t m = filter_byte(l, (unsigned char)raw[i], out);
      if (m > 0) {
        memcpy(l->buf + l->len, out, m);
        l->len += m;
      }
    }
  } else if (n == 0) {
    l->src_eof = true;
    char out[LIT_LEN];
    size_t m = filter_flush(l, out);
    if (m > 0) {
      memcpy(l->buf + l->len, out, m);
      l->len += m;
    }
  } else if (errno != EAGAIN && errno != EWOULDBLOCK) {
    l->src_eof = true;
    char out[LIT_LEN];
    size_t m = filter_flush(l, out);
    if (m > 0) {
      memcpy(l->buf + l->len, out, m);
      l->len += m;
    }
  }
}

int main(int argc, char **argv) {
  (void)argc; /* 引数はそのまま子へ渡すだけ */
  /* 本物の ffprobe の場所 (試験のときだけ環境変数で差し替える) */
  const char *real = getenv("FFPROBE_REAL");
  if (real == NULL || real[0] == '\0') real = REAL_FFPROBE;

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

  struct lane lanes[3];
  memset(lanes, 0, sizeof(lanes));
  /* 0: 自分の stdin -> 子の stdin */
  lanes[0].src = STDIN_FILENO; lanes[0].dst = in_pipe[1];
  /* 1: 子の stdout -> 自分の stdout (印字の除去フィルタ付き) */
  lanes[1].src = out_pipe[0]; lanes[1].dst = STDOUT_FILENO;
  lanes[1].filter = true;
  /* 2: 子の stderr -> 自分の stderr */
  lanes[2].src = err_pipe[0]; lanes[2].dst = STDERR_FILENO;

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

    /* 読み書きを 1 回の poll でまとめて待つ (ffmpeg-tee と同じ) */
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
      bool want_write = lanes[i].len > 0 && !lanes[i].dst_closed;
      if (want_write) {
        pf[2 * i + 1].fd = lanes[i].dst;
        pf[2 * i + 1].events = POLLOUT;
      }
    }
    poll(pf, 6, 50);

    for (int i = 0; i < 3; i++)
      if (pf[2 * i].revents & (POLLIN | POLLHUP | POLLERR)) lane_fill(&lanes[i]);
    for (int i = 0; i < 3; i++)
      if (pf[2 * i + 1].revents & (POLLOUT | POLLERR | POLLHUP)) lane_flush(&lanes[i]);
    /* poll の合図が無くても、溜まっていて書ける相手にはその場で流す */
    for (int i = 0; i < 3; i++)
      if (lanes[i].len > 0 && !lanes[i].dst_closed && pf[2 * i + 1].fd < 0)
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

  if (WIFEXITED(status)) return WEXITSTATUS(status);
  if (WIFSIGNALED(status)) {
    signal(WTERMSIG(status), SIG_DFL);
    raise(WTERMSIG(status));
  }
  return 127;
}
