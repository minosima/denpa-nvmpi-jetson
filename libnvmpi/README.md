# libnvmpi の ref 版ソース

jocover/jetson-ffmpeg の libnvmpi に、参照モード (ref mode) と
エンコーダのプールモードを追加したソースです。ライセンスは元の
jetson-ffmpeg と同じ MIT です
(キットの licenses/MIT-jetson-ffmpeg.txt を参照)。

- nvmpi.h — `nvmpi_decoder_set_ref_mode()` / `nvmpi_decoder_get_frame_ref()` /
  `nvmpi_frame_release()` の宣言と、エンコーダのプールモード
  (`nvEncParam.pool_mode` / `nvmpi_encoder_pool_enabled()` /
  `nvmpi_encoder_put_frame_cuda()`) の宣言を追加
- nvmpi_dec.cpp — デコーダのプールバッファをコピーせずに参照する
  get_frame_ref の実装を追加
- nvmpi_enc.cpp — エンコーダのプールモードの実装を追加
  (NvBufferCreateEx の dmabuf プールをエンコーダ生成時に確保し、
  CUDA フレームを GPU で 1 回ピッチコピーして DMABUF で渡す)

scripts/build-libnvmpi.sh が、jetson-ffmpeg のクローンへこの3ファイルを
上書きしてからビルドします。ffmpeg 側の対応は
patches/ffmpeg-nvmpi2-decoder.patch (NVMPI_USE_REF) と
patches/ffmpeg-nvmpi.patch (エンコーダの CUDA フレーム受け付け) です。
