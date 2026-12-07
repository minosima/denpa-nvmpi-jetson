#ifndef __NVMPI_H__
#define __NVMPI_H__
#include <stdlib.h>
#include <stdbool.h>

typedef struct nvmpictx nvmpictx;

typedef enum {
	NV_PIX_NV12,
	NV_PIX_YUV420
}nvPixFormat;

typedef struct _NVENCPARAM{
	unsigned int width;
	unsigned int height;
	unsigned int profile;
	unsigned int level;
	unsigned int bitrate;
	unsigned int peak_bitrate;
	char enableLossless;
	char mode_vbr;
	char insert_spspps_idr;
	unsigned int iframe_interval;
	unsigned int idr_interval;
	unsigned int fps_n;
	unsigned int fps_d;
	int capture_num;
	unsigned int max_b_frames;
	unsigned int refs;
	unsigned int qmax;
	unsigned int qmin;
	unsigned int hw_preset_type;
	int pool_mode;

} nvEncParam;

typedef struct _NVPACKET{
	unsigned long flags;
	unsigned long payload_size;
	unsigned char *payload;
	unsigned long  pts;
} nvPacket;

typedef struct _NVFRAME{
	unsigned long flags;
	unsigned long payload_size[3];
	unsigned char *payload[3];
	unsigned int linesize[3];
	nvPixFormat type;
	unsigned int width;
	unsigned int height;
	time_t timestamp;
}nvFrame;



typedef enum {
	NV_VIDEO_CodingUnused,
	NV_VIDEO_CodingH264,             /**< H.264 */
	NV_VIDEO_CodingMPEG4,              /**< MPEG-4 */
	NV_VIDEO_CodingMPEG2,              /**< MPEG-2 */
	NV_VIDEO_CodingVP8,                /**< VP8 */
	NV_VIDEO_CodingVP9,                /**< VP9 */
	NV_VIDEO_CodingHEVC,               /**< H.265/HEVC */
} nvCodingType;

#ifdef __cplusplus
extern "C" {
#endif

	nvmpictx* nvmpi_create_decoder(nvCodingType codingType,nvPixFormat pixFormat);

	int nvmpi_decoder_put_packet(nvmpictx* ctx,nvPacket* packet);

	int nvmpi_decoder_get_frame(nvmpictx* ctx,nvFrame* frame,bool wait);

	/* Reference-counted frame delivery (zero-copy). When ref mode is
	 * enabled before decoding starts, decoded frames are transformed
	 * into a small pool of pitch-linear dmabuf buffers and
	 * nvmpi_decoder_get_frame_ref fills the nvFrame with pointers
	 * directly into the pool buffer (no copy). The caller receives an
	 * opaque handle and must call nvmpi_frame_release(handle) when it
	 * no longer needs the frame; the pool slot is reused only after
	 * that. If the returned handle is NULL, the frame uses the legacy
	 * buffers and must be copied out before the next call, exactly
	 * like nvmpi_decoder_get_frame. *span receives the byte span from
	 * frame->payload[0] to the end of the last plane. */
	void nvmpi_decoder_set_ref_mode(nvmpictx* ctx,int enable);

	int nvmpi_decoder_get_frame_ref(nvmpictx* ctx,nvFrame* frame,bool wait,void** handle,unsigned long* span);

	void nvmpi_frame_release(void* handle);

	/* The dmabuf fd of the pool buffer behind a reference-mode frame
	 * handle, or -1 if the handle is not a pool frame. The fd belongs
	 * to the pool: it stays valid while the handle is held (until
	 * nvmpi_frame_release) and must not be closed by the caller. It
	 * lets a consumer map the decoded buffer directly (e.g. as an
	 * EGLImage for CUDA) instead of copying the pixels out of the
	 * CPU mapping. */
	int nvmpi_frame_get_fd(void* handle);

	/* A serial number identifying the pool a reference-mode frame
	 * handle belongs to (0 if none). A pool's fds are fixed for the
	 * pool's lifetime, so (pool id, fd) uniquely identifies one
	 * pool buffer across decoder flushes and pool recreations;
	 * consumers that cache per-buffer state (e.g. an EGLImage) can
	 * key the cache on it safely. */
	unsigned long nvmpi_frame_get_pool_id(void* handle);

	int nvmpi_decoder_close(nvmpictx* ctx);

	nvmpictx* nvmpi_create_encoder(nvCodingType codingType,nvEncParam * param);

	/* Pool-based frame input for the encoder (the counterpart of the
	 * decoder's ref mode). When pool_mode is set in nvEncParam, a pool
	 * of pitch-linear dmabuf buffers is allocated before the encoder
	 * is created and the input plane is set up with those buffers
	 * (V4L2_MEMORY_DMABUF). nvmpi_encoder_put_frame_cuda then copies a
	 * CUDA frame into a free pool slot with one pitch copy per plane
	 * on the GPU and queues the slot; slots are recycled as the
	 * encoder returns input buffers. cuda_ctx and cuda_stream are the
	 * CUDA context and stream the frames belong to (the caller keeps
	 * ownership; the context is only pushed for the copy). Returns 1
	 * from nvmpi_encoder_pool_enabled when the encoder was created in
	 * pool mode. Encoders created without pool_mode keep using
	 * nvmpi_encoder_put_frame exactly as before. */
	int nvmpi_encoder_pool_enabled(nvmpictx* ctx);

	int nvmpi_encoder_put_frame_cuda(nvmpictx* ctx,void* cuda_ctx,void* cuda_stream,void* const planes[3],const int linesize[3],unsigned long timestamp);

	int nvmpi_encoder_put_frame(nvmpictx* ctx,nvFrame* frame);

	int nvmpi_encoder_get_packet(nvmpictx* ctx,nvPacket* packet);

	int nvmpi_encoder_close(nvmpictx* ctx);

#ifdef __cplusplus
}
#endif

#endif /*__NVMPI_H__*/
