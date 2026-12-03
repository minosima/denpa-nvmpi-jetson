# libnvmpi の ref 版ソース

jocover/jetson-ffmpeg の libnvmpi に、参照モード (ref mode) を追加した
ソースです。ライセンスは元の jetson-ffmpeg と同じ MIT です
(キットの licenses/MIT-jetson-ffmpeg.txt を参照)。

- nvmpi.h — `nvmpi_decoder_set_ref_mode()` / `nvmpi_decoder_get_frame_ref()` /
  `nvmpi_frame_release()` の宣言を追加
- nvmpi_dec.cpp — デコーダのプールバッファをコピーせずに参照する
  get_frame_ref の実装を追加

scripts/build-libnvmpi.sh が、jetson-ffmpeg のクローンへこの2ファイルを
上書きしてからビルドします。ffmpeg 側の対応は
patches/ffmpeg-nvmpi2-decoder.patch (NVMPI_USE_REF) です。
