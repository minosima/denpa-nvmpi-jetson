#!/bin/bash
# denpa-ffmpeg-nvmpi イメージのビルド後確認。
# docker build の中では Tegra ライブラリがハードウェアを触りに行くため確認できないので、
# デバイスを渡したコンテナでここで確認する。
# あわせて、派生イメージに同梱する Tegra ライブラリの範囲を ldd で洗い出す。
export LD_LIBRARY_PATH=/opt/nvmpi/lib:/opt/tegra-libs/tegra:/opt/tegra-libs/tegra-egl:/opt/tegra-libs/egl/usr/lib/aarch64-linux-gnu
echo "=== encoders ==="
/usr/local/bin/ffmpeg -hide_banner -encoders 2>&1 | grep -E "nvmpi"
echo "=== ldd ffmpeg ==="
ldd /usr/local/bin/ffmpeg
echo "=== ldd libavcodec ==="
ldd /usr/local/lib/libavcodec.so.63
echo "=== ldd libnvmpi ==="
ldd /opt/nvmpi/lib/libnvmpi.so.1.0.0
echo "=== yadif_cuda (filters) ==="
/usr/local/bin/ffmpeg -hide_banner -filters 2>&1 | grep -E "yadif_cuda|hwupload_cuda|hwdownload"
echo "=== yadif_cuda (smoke run) ==="
/usr/local/bin/ffmpeg -hide_banner -init_hw_device cuda=gpu:0 -filter_hw_device gpu -f lavfi -i testsrc2=duration=1:size=320x240:rate=30 -vf "format=yuv420p,hwupload_cuda,yadif_cuda=mode=send_frame,hwdownload,format=yuv420p" -f null - 2>&1 | tail -3
echo "=== not-found check ==="
ldd /usr/local/bin/ffmpeg /usr/local/lib/libavcodec.so.63 /opt/nvmpi/lib/libnvmpi.so.1.0.0 | grep "not found" || echo "none"
echo "=== done ==="
