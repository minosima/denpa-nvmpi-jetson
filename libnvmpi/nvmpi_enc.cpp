#include "nvmpi.h"
#include "NvVideoEncoder.h"
#include "nvbuf_utils.h"
#include <vector>
#include <iostream>
#include <thread>
#include <unistd.h>
#include <queue>
#include <mutex>
#include <dlfcn.h>
#include <cuda.h>
#include <cudaEGL.h>
#include <EGL/egl.h>

#define CHUNK_SIZE 2*1024*1024
#define MAX_BUFFERS 32
#define TEST_ERROR(condition, message, errorCode)    \
	if (condition)                               \
{                                                    \
	std::cout<< message;                         \
}


using namespace std;

struct nvmpictx{
	NvVideoEncoder *enc;
	int index;
	std::queue<int> * packet_pools;
	uint32_t width;
	uint32_t height;
	uint32_t profile;
	bool enableLossless;
	uint32_t bitrate;
	uint32_t peak_bitrate;
	uint32_t raw_pixfmt;
	uint32_t encoder_pixfmt;
	enum v4l2_mpeg_video_bitrate_mode ratecontrol;
	enum v4l2_mpeg_video_h264_level level;
	enum v4l2_enc_hw_preset_type hw_preset_type;
	uint32_t iframe_interval;
	uint32_t idr_interval;
	uint32_t fps_n;
	uint32_t fps_d;
	bool enable_extended_colorformat;
	uint32_t qmax;
	uint32_t qmin;
	uint32_t num_b_frames;
	uint32_t num_reference_frames;
	bool insert_sps_pps_at_idr;

	uint32_t packets_buf_size;
	uint32_t packets_num;
	unsigned char * packets[MAX_BUFFERS];
	uint32_t packets_size[MAX_BUFFERS];
	bool packets_keyflag[MAX_BUFFERS];
	uint64_t timestamp[MAX_BUFFERS];
	int buf_index;

	/* Pool mode (see nvmpi.h). The pool buffers are allocated before
	 * the encoder is created: allocating them after the encoder and
	 * its DQ thread are running crashes in NvBufferCreateEx
	 * (measured 2026-12-04, zerocopy probes). pool_active is set only
	 * when the input plane was actually set up with the pool.
	 * The input format is YUV420M, so a pool buffer has 3 planes
	 * (nvbuf_utils' MAX_NUM_PLANES is 4 and counts a plane this
	 * format does not have).
	 * These fields must NOT have in-class initializers: nvmpi_dec.cpp
	 * defines its own struct nvmpictx under the same name, the two
	 * implicit constructors merge into one weak symbol (the
	 * decoder's), and a non-trivial constructor here would make
	 * operator new call the decoder's constructor on this smaller
	 * struct, writing past the allocation (heap corruption, measured
	 * 2026-12-04). nvmpi_create_encoder initializes every pool field
	 * explicitly instead. */
	bool pool_active;
	int pool_num;
	int pool_fds[MAX_BUFFERS];
	NvBuffer* pool_bufs[MAX_BUFFERS];
	unsigned int pool_pitch[3];
	std::queue<int> * pool_free;
	/* Per-slot EGL image and CUDA graphics resource for the pool
	 * copy, created on the slot's first use and kept until
	 * enc_pool_free: the pool fds never change, so creating and
	 * registering them again for every frame is pure overhead.
	 * No in-class initializers (see the pool note above);
	 * nvmpi_create_encoder and enc_pool_alloc initialize these. */
	EGLImageKHR pool_images[MAX_BUFFERS];
	CUgraphicsResource pool_resources[MAX_BUFFERS];
};

/* CUDA / EGL entry points for the pool copy, loaded lazily with
 * dlopen so that libnvmpi gains no new hard dependencies: the
 * libraries are already present wherever CUDA frames can exist.
 * The EGL display is process-wide and kept for the process lifetime. */
struct enc_cuda_api {
	bool tried{false};
	bool ok{false};
	EGLDisplay display{EGL_NO_DISPLAY};
	/* The EGL frame mapping is done under a context created here, not
	 * under the caller's context: cuGraphicsResourceGetMappedEglFrame
	 * crashes inside the driver when the current context is the device
	 * primary context (which is what FFmpeg's hwcontext_cuda retains).
	 * Measured 2026-12-04 with the zerocopy probes: the same mapping
	 * succeeds under a cuCtxCreate context and segfaults under a
	 * cuDevicePrimaryCtxRetain one. Device pointers made under the
	 * caller's context stay readable here (one virtual address space
	 * per device); the caller synchronizes its own stream before the
	 * copy, so no cross-context ordering is left open. */
	CUcontext own_ctx{nullptr};
	decltype(&cuInit) pCuInit{nullptr};
	decltype(&cuDeviceGet) pCuDeviceGet{nullptr};
	decltype(&cuCtxCreate) pCuCtxCreate{nullptr};
	decltype(&cuCtxPushCurrent) pCuCtxPushCurrent{nullptr};
	decltype(&cuCtxPopCurrent) pCuCtxPopCurrent{nullptr};
	decltype(&cuCtxSynchronize) pCuCtxSynchronize{nullptr};
	decltype(&cuStreamSynchronize) pCuStreamSynchronize{nullptr};
	decltype(&cuMemcpy2D) pCuMemcpy2D{nullptr};
	decltype(&cuGraphicsEGLRegisterImage) pCuGraphicsEGLRegisterImage{nullptr};
	decltype(&cuGraphicsResourceGetMappedEglFrame) pCuGraphicsResourceGetMappedEglFrame{nullptr};
	decltype(&cuGraphicsUnregisterResource) pCuGraphicsUnregisterResource{nullptr};
	decltype(&eglGetDisplay) pEglGetDisplay{nullptr};
	decltype(&eglInitialize) pEglInitialize{nullptr};
};

static enc_cuda_api g_enc_cuda;
static std::mutex g_enc_cuda_mutex;

static bool enc_cuda_api_load(){
	std::lock_guard<std::mutex> lk(g_enc_cuda_mutex);
	if (g_enc_cuda.tried) return g_enc_cuda.ok;
	g_enc_cuda.tried = true;

	void* libcuda = dlopen("libcuda.so.1", RTLD_NOW);
	void* libegl = dlopen("libEGL.so.1", RTLD_NOW);
	if (!libcuda || !libegl) {
		std::cerr << "nvmpi: pool mode needs libcuda.so.1 and libEGL.so.1" << std::endl;
		return false;
	}

	enc_cuda_api& a = g_enc_cuda;
	a.pCuInit = (decltype(&cuInit)) dlsym(libcuda, "cuInit");
	a.pCuDeviceGet = (decltype(&cuDeviceGet)) dlsym(libcuda, "cuDeviceGet");
	a.pCuCtxCreate = (decltype(&cuCtxCreate)) dlsym(libcuda, "cuCtxCreate_v2");
	a.pCuCtxPushCurrent = (decltype(&cuCtxPushCurrent)) dlsym(libcuda, "cuCtxPushCurrent_v2");
	a.pCuCtxPopCurrent = (decltype(&cuCtxPopCurrent)) dlsym(libcuda, "cuCtxPopCurrent_v2");
	a.pCuCtxSynchronize = (decltype(&cuCtxSynchronize)) dlsym(libcuda, "cuCtxSynchronize");
	a.pCuStreamSynchronize = (decltype(&cuStreamSynchronize)) dlsym(libcuda, "cuStreamSynchronize");
	a.pCuMemcpy2D = (decltype(&cuMemcpy2D)) dlsym(libcuda, "cuMemcpy2D_v2");
	a.pCuGraphicsEGLRegisterImage = (decltype(&cuGraphicsEGLRegisterImage)) dlsym(libcuda, "cuGraphicsEGLRegisterImage");
	a.pCuGraphicsResourceGetMappedEglFrame = (decltype(&cuGraphicsResourceGetMappedEglFrame)) dlsym(libcuda, "cuGraphicsResourceGetMappedEglFrame");
	a.pCuGraphicsUnregisterResource = (decltype(&cuGraphicsUnregisterResource)) dlsym(libcuda, "cuGraphicsUnregisterResource");
	a.pEglGetDisplay = (decltype(&eglGetDisplay)) dlsym(libegl, "eglGetDisplay");
	a.pEglInitialize = (decltype(&eglInitialize)) dlsym(libegl, "eglInitialize");
	if (!a.pCuInit || !a.pCuDeviceGet || !a.pCuCtxCreate ||
	    !a.pCuCtxPushCurrent || !a.pCuCtxPopCurrent || !a.pCuCtxSynchronize ||
	    !a.pCuStreamSynchronize || !a.pCuMemcpy2D ||
	    !a.pCuGraphicsEGLRegisterImage || !a.pCuGraphicsResourceGetMappedEglFrame ||
	    !a.pCuGraphicsUnregisterResource || !a.pEglGetDisplay || !a.pEglInitialize) {
		std::cerr << "nvmpi: pool mode could not resolve CUDA/EGL symbols" << std::endl;
		return false;
	}

	a.display = a.pEglGetDisplay(EGL_DEFAULT_DISPLAY);
	if (a.display == EGL_NO_DISPLAY || !a.pEglInitialize(a.display, nullptr, nullptr)) {
		std::cerr << "nvmpi: pool mode could not initialize EGL" << std::endl;
		a.display = EGL_NO_DISPLAY;
		return false;
	}

	{
		CUdevice dev;
		if (a.pCuInit(0) != CUDA_SUCCESS ||
		    a.pCuDeviceGet(&dev, 0) != CUDA_SUCCESS ||
		    a.pCuCtxCreate(&a.own_ctx, 0, dev) != CUDA_SUCCESS) {
			std::cerr << "nvmpi: pool mode could not create its CUDA context" << std::endl;
			a.own_ctx = nullptr;
			return false;
		}
		/* Creation leaves the context current on this thread; the
		 * puts push it themselves. */
		a.pCuCtxPopCurrent(nullptr);
	}

	a.ok = true;
	return true;
}

/* Allocate the encoder input pool (pitch-linear YUV420 dmabuf
 * buffers). Must be called before the encoder is created. On
 * failure the caller drops the partial pool with enc_pool_free. */
static bool enc_pool_alloc(nvmpictx* ctx, int num){
	if (num < 1 || num > MAX_BUFFERS) return false;

	NvBufferCreateParams cp = {0};
	cp.width = ctx->width;
	cp.height = ctx->height;
	cp.layout = NvBufferLayout_Pitch;
	cp.payloadType = NvBufferPayload_SurfArray;
	cp.colorFormat = NvBufferColorFormat_YUV420;

	for (int i = 0; i < MAX_BUFFERS; i++) {
		ctx->pool_fds[i] = -1;
		ctx->pool_bufs[i] = nullptr;
		ctx->pool_images[i] = EGL_NO_IMAGE_KHR;
		ctx->pool_resources[i] = nullptr;
	}
	for (int i = 0; i < num; i++) {
		if (NvBufferCreateEx(&ctx->pool_fds[i], &cp) != 0) {
			std::cerr << "nvmpi: pool buffer allocation failed" << std::endl;
			return false;
		}
	}

	NvBufferParams par;
	if (NvBufferGetParams(ctx->pool_fds[0], &par) != 0) return false;
	for (int pl = 0; pl < 3; pl++)
		ctx->pool_pitch[pl] = par.pitch[pl];

	/* The wrappers describe the buffers to the encoder's input plane.
	 * Plane sizes follow the visible picture, as in the zerocopy
	 * probes (the driver takes the layout from the dmabuf itself). */
	NvBuffer::NvBufferPlaneFormat fmts[3];
	const uint32_t pw[3] = {ctx->width, (ctx->width + 1) / 2, (ctx->width + 1) / 2};
	const uint32_t ph[3] = {ctx->height, (ctx->height + 1) / 2, (ctx->height + 1) / 2};
	for (int pl = 0; pl < 3; pl++) {
		fmts[pl].width = pw[pl];
		fmts[pl].height = ph[pl];
		fmts[pl].bytesperpixel = 1;
		fmts[pl].stride = pw[pl];
		fmts[pl].sizeimage = pw[pl] * ph[pl];
	}
	for (int i = 0; i < num; i++) {
		NvBuffer* nb = new NvBuffer(V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE,
		                            V4L2_MEMORY_DMABUF, 3, fmts, i);
		for (int pl = 0; pl < 3; pl++)
			nb->planes[pl].fd = ctx->pool_fds[i];
		ctx->pool_bufs[i] = nb;
	}

	ctx->pool_free = new std::queue<int>;
	for (int i = 0; i < num; i++) ctx->pool_free->push(i);
	ctx->pool_num = num;
	return true;
}

static void enc_pool_free(nvmpictx* ctx){
	/* Release the per-slot EGL mappings kept for the pool copy
	 * before the buffers go away. Unregistering needs the pool's
	 * own CUDA context current; if the CUDA API never loaded,
	 * nothing was ever cached. */
	bool any_cached = false;
	for (int i = 0; i < MAX_BUFFERS; i++)
		if (ctx->pool_resources[i] || ctx->pool_images[i] != EGL_NO_IMAGE_KHR) { any_cached = true; break; }
	if (any_cached && enc_cuda_api_load()) {
		enc_cuda_api& a = g_enc_cuda;
		if (a.pCuCtxPushCurrent(a.own_ctx) == CUDA_SUCCESS) {
			for (int i = 0; i < MAX_BUFFERS; i++) {
				if (ctx->pool_resources[i]) {
					a.pCuGraphicsUnregisterResource(ctx->pool_resources[i]);
					ctx->pool_resources[i] = nullptr;
				}
			}
			a.pCuCtxPopCurrent(nullptr);
		}
		for (int i = 0; i < MAX_BUFFERS; i++) {
			if (ctx->pool_images[i] != EGL_NO_IMAGE_KHR) {
				NvDestroyEGLImage(a.display, ctx->pool_images[i]);
				ctx->pool_images[i] = EGL_NO_IMAGE_KHR;
			}
		}
	}
	/* Safe on encoders that never allocated a pool: the arrays are
	 * zero-initialized, so every entry is skipped. */
	for (int i = 0; i < MAX_BUFFERS; i++) {
		delete ctx->pool_bufs[i];
		ctx->pool_bufs[i] = nullptr;
		if (ctx->pool_fds[i] > 0) {
			NvBufferDestroy(ctx->pool_fds[i]);
			ctx->pool_fds[i] = -1;
		}
	}
	delete ctx->pool_free;
	ctx->pool_free = nullptr;
	ctx->pool_num = 0;
	ctx->pool_active = false;
}


static bool encoder_capture_plane_dq_callback(struct v4l2_buffer *v4l2_buf, NvBuffer * buffer, NvBuffer * shared_buffer, void *arg){

	nvmpictx *ctx = (nvmpictx *) arg;
	NvVideoEncoder *enc = ctx->enc;
	//uint32_t frame_num = ctx->enc->capture_plane.getTotalDequeuedBuffers() - 1;

	if (v4l2_buf == NULL)
	{
		cout << "Error while dequeing buffer from output plane" << endl;
		return false;
	}

	if (buffer->planes[0].bytesused == 0)
	{
		cout << "Got 0 size buffer in capture \n";
		return false;
	}

	if(ctx->packets_buf_size < buffer->planes[0].bytesused){

		ctx->packets_buf_size=buffer->planes[0].bytesused;

		for(int index=0;index< ctx->packets_num;index++){
			delete[] ctx->packets[index];
			ctx->packets[index]=new unsigned char[ctx->packets_buf_size];	
		}
	}

	ctx->packets_size[ctx->buf_index]=buffer->planes[0].bytesused;
	memcpy(ctx->packets[ctx->buf_index],buffer->planes[0].data,buffer->planes[0].bytesused);

	ctx->timestamp[ctx->buf_index] = (v4l2_buf->timestamp.tv_usec % 1000000) + (v4l2_buf->timestamp.tv_sec * 1000000UL);

	ctx->packet_pools->push(ctx->buf_index);

	v4l2_ctrl_videoenc_outputbuf_metadata enc_metadata;
	ctx->enc->getMetadata(v4l2_buf->index, enc_metadata);
	if(enc_metadata.KeyFrame){
		ctx->packets_keyflag[ctx->buf_index]=true;
	}else{
		ctx->packets_keyflag[ctx->buf_index]=false;
	}

	ctx->buf_index=(ctx->buf_index+1)%ctx->packets_num;	

	if (ctx->enc->capture_plane.qBuffer(*v4l2_buf, NULL) < 0)
	{

		ERROR_MSG("Error while Qing buffer at capture plane");
		return false;
	}

	return true;
}


nvmpictx* nvmpi_create_encoder(nvCodingType codingType,nvEncParam * param){

	int ret;
	log_level = LOG_LEVEL_INFO;
	nvmpictx *ctx=new nvmpictx;

	/* The pool fields are initialized here, and the struct must not
	 * gain in-class initializers for them: nvmpi_dec.cpp defines
	 * another struct nvmpictx in the global namespace, the implicit
	 * constructors merge into one weak symbol (the decoder's), and
	 * a non-trivial constructor here would make operator new run
	 * the decoder's constructor on this struct (see the note at the
	 * pool fields). */
	ctx->pool_active = false;
	ctx->pool_num = 0;
	memset(ctx->pool_fds, 0, sizeof(ctx->pool_fds));
	memset(ctx->pool_bufs, 0, sizeof(ctx->pool_bufs));
	memset(ctx->pool_pitch, 0, sizeof(ctx->pool_pitch));
	ctx->pool_free = nullptr;
	for (int i = 0; i < MAX_BUFFERS; i++) {
		ctx->pool_images[i] = EGL_NO_IMAGE_KHR;
		ctx->pool_resources[i] = nullptr;
	}
	ctx->index=0;
	ctx->width=param->width;
	ctx->height=param->height;
	ctx->enableLossless=false;
	ctx->bitrate=param->bitrate;
	ctx->ratecontrol = V4L2_MPEG_VIDEO_BITRATE_MODE_CBR;	
	ctx->idr_interval = param->idr_interval;
	ctx->fps_n = param->fps_n;
	ctx->fps_d = param->fps_d;
	ctx->iframe_interval = param->iframe_interval;
	ctx->packet_pools=new std::queue<int>;
	ctx->buf_index=0;
	ctx->enable_extended_colorformat=false;
	ctx->packets_num=param->capture_num;
	ctx->qmax=param->qmax;
	ctx->qmin=param->qmin;
	ctx->num_b_frames=param->max_b_frames;
	ctx->num_reference_frames=param->refs;
	ctx->insert_sps_pps_at_idr=(param->insert_spspps_idr==1)?true:false;

	switch(param->profile){
		case 77://FF_PROFILE_H264_MAIN
			ctx->profile=V4L2_MPEG_VIDEO_H264_PROFILE_MAIN;
			break;
		case 66://FF_PROFILE_H264_BASELINE
			ctx->profile=V4L2_MPEG_VIDEO_H264_PROFILE_BASELINE;
			break;
		case 100://FF_PROFILE_H264_HIGH
			ctx->profile=V4L2_MPEG_VIDEO_H264_PROFILE_HIGH;
			break;

		default:
			ctx->profile=V4L2_MPEG_VIDEO_H264_PROFILE_MAIN;
			break;

	}

	switch(param->level){
		case 10:
			ctx->level=V4L2_MPEG_VIDEO_H264_LEVEL_1_0;
			break;
		case 11:
			ctx->level=V4L2_MPEG_VIDEO_H264_LEVEL_1_1;
			break;
		case 12:
			ctx->level=V4L2_MPEG_VIDEO_H264_LEVEL_1_2;
			break;
		case 13:
			ctx->level=V4L2_MPEG_VIDEO_H264_LEVEL_1_3;
			break;
		case 20:
			ctx->level=V4L2_MPEG_VIDEO_H264_LEVEL_2_0;
			break;
		case 21:
			ctx->level=V4L2_MPEG_VIDEO_H264_LEVEL_2_1;
			break;
		case 22:
			ctx->level=V4L2_MPEG_VIDEO_H264_LEVEL_2_2;
			break;
		case 30:
			ctx->level=V4L2_MPEG_VIDEO_H264_LEVEL_3_0;
			break;
		case 31:
			ctx->level=V4L2_MPEG_VIDEO_H264_LEVEL_3_1;
			break;
		case 32:
			ctx->level=V4L2_MPEG_VIDEO_H264_LEVEL_3_2;
			break;
		case 40:
			ctx->level=V4L2_MPEG_VIDEO_H264_LEVEL_4_0;
			break;
		case 41:
			ctx->level=V4L2_MPEG_VIDEO_H264_LEVEL_4_1;
			break;
		case 42:
			ctx->level=V4L2_MPEG_VIDEO_H264_LEVEL_4_2;
			break;
		case 50:
			ctx->level=V4L2_MPEG_VIDEO_H264_LEVEL_5_0;
			break;
		case 51:
			ctx->level=V4L2_MPEG_VIDEO_H264_LEVEL_5_1;
			break;
		default:
			ctx->level=V4L2_MPEG_VIDEO_H264_LEVEL_5_1;
			break;	
	}

	switch(param->hw_preset_type){
		case 1:
			ctx->hw_preset_type = V4L2_ENC_HW_PRESET_ULTRAFAST;
			break;
		case 2:
			ctx->hw_preset_type = V4L2_ENC_HW_PRESET_FAST;
			break;
		case 3:
			ctx->hw_preset_type = V4L2_ENC_HW_PRESET_MEDIUM;
			break;
		case 4:
			ctx->hw_preset_type = V4L2_ENC_HW_PRESET_SLOW;
			break;
		default:
			ctx->hw_preset_type = V4L2_ENC_HW_PRESET_MEDIUM;
			break;

	}



	if(param->enableLossless)
		ctx->enableLossless=true;

	if(param->mode_vbr)
		ctx->ratecontrol=V4L2_MPEG_VIDEO_BITRATE_MODE_VBR;

	ctx->packets_buf_size=CHUNK_SIZE;

	for(int index=0;index<MAX_BUFFERS;index++)
		ctx->packets[index]=new unsigned char[ctx->packets_buf_size];

	if(codingType==NV_VIDEO_CodingH264){
		ctx->encoder_pixfmt=V4L2_PIX_FMT_H264;
	}else if(codingType==NV_VIDEO_CodingHEVC){
		ctx->encoder_pixfmt=V4L2_PIX_FMT_H265;
	}

	/* Pool mode: the pool must exist before the encoder is created
	 * (see the note in the context struct). If allocation fails, the
	 * encoder is created without a pool and CUDA frames are refused
	 * later; system-memory frames are unaffected. */
	if (param->pool_mode) {
		if (!enc_pool_alloc(ctx, (int)ctx->packets_num))
			enc_pool_free(ctx);
	}

	ctx->enc=NvVideoEncoder::createVideoEncoder("enc0");
	TEST_ERROR(!ctx->enc, "Could not create encoder",ret);

	ret = ctx->enc->setCapturePlaneFormat(ctx->encoder_pixfmt, ctx->width,ctx->height, CHUNK_SIZE);

	TEST_ERROR(ret < 0, "Could not set output plane format", ret);

	switch (ctx->profile)
	{
		case V4L2_MPEG_VIDEO_H265_PROFILE_MAIN10:
			ctx->raw_pixfmt = V4L2_PIX_FMT_P010M;
			break;
		case V4L2_MPEG_VIDEO_H265_PROFILE_MAIN:
		default:
			ctx->raw_pixfmt = V4L2_PIX_FMT_YUV420M;
	}

	if (ctx->enableLossless && codingType == NV_VIDEO_CodingH264)
	{
		ctx->profile = V4L2_MPEG_VIDEO_H264_PROFILE_HIGH_444_PREDICTIVE;
		ret = ctx->enc->setOutputPlaneFormat(V4L2_PIX_FMT_YUV444M, ctx->width,ctx->height);
	}
	else{
		ret = ctx->enc->setOutputPlaneFormat(ctx->raw_pixfmt, ctx->width,ctx->height);
	}

	TEST_ERROR(ret < 0, "Could not set output plane format", ret);

	ret = ctx->enc->setBitrate(ctx->bitrate);
	TEST_ERROR(ret < 0, "Could not set encoder bitrate", ret);

	ret=ctx->enc->setHWPresetType(ctx->hw_preset_type);
	TEST_ERROR(ret < 0, "Could not set encoder HW Preset Type", ret);

	if(ctx->num_reference_frames){
		ret = ctx->enc->setNumReferenceFrames(ctx->num_reference_frames);
		TEST_ERROR(ret < 0, "Could not set num reference frames", ret);
	}

	if(ctx->num_b_frames != (uint32_t) -1 && codingType == NV_VIDEO_CodingH264 ){
		ret = ctx->enc->setNumBFrames(ctx->num_b_frames);
		TEST_ERROR(ret < 0, "Could not set number of B Frames", ret);
	}


	if (codingType == NV_VIDEO_CodingH264 || codingType == NV_VIDEO_CodingHEVC)
	{
		ret = ctx->enc->setProfile(ctx->profile);
		TEST_ERROR(ret < 0, "Could not set encoder profile", ret);
	}

	if( codingType== NV_VIDEO_CodingH264){
		ret = ctx->enc->setLevel(ctx->level);
		TEST_ERROR(ret < 0, "Could not set encoder level", ret);
	}


	if (ctx->enableLossless){
		ret = ctx->enc->setConstantQp(0);
		TEST_ERROR(ret < 0, "Could not set encoder constant qp=0", ret);

	}else{

		ret = ctx->enc->setRateControlMode(ctx->ratecontrol);
		TEST_ERROR(ret < 0, "Could not set encoder rate control mode", ret);

		if (ctx->ratecontrol == V4L2_MPEG_VIDEO_BITRATE_MODE_VBR){

			uint32_t peak_bitrate;
			if (ctx->peak_bitrate < ctx->bitrate)
				peak_bitrate = 1.2f * ctx->bitrate;
			else
				peak_bitrate = ctx->peak_bitrate;
			ret = ctx->enc->setPeakBitrate(peak_bitrate);
			TEST_ERROR(ret < 0, "Could not set encoder peak bitrate", ret);
		}
	}

	ret = ctx->enc->setIDRInterval(ctx->idr_interval);
	TEST_ERROR(ret < 0, "Could not set encoder IDR interval", ret);

	if(ctx->qmax>0 ||ctx->qmin >0){
		ctx->enc->setQpRange(ctx->qmin, ctx->qmax, ctx->qmin,ctx->qmax, ctx->qmin, ctx->qmax);	
	}
	ret = ctx->enc->setIFrameInterval(ctx->iframe_interval);
	TEST_ERROR(ret < 0, "Could not set encoder I-Frame interval", ret);
	
	if(ctx->insert_sps_pps_at_idr){
		ret = ctx->enc->setInsertSpsPpsAtIdrEnabled(true);
		TEST_ERROR(ret < 0, "Could not set insertSPSPPSAtIDR", ret);
	}

	ret = ctx->enc->setFrameRate(ctx->fps_n, ctx->fps_d);
	TEST_ERROR(ret < 0, "Could not set framerate", ret);


	/* The pool only matches the YUV420M input format that
	 * setOutputPlaneFormat was given above (the lossless H.264 path
	 * takes YUV444M instead). Any other case drops the pool and uses
	 * the legacy USERPTR setup. */
	if (ctx->pool_num > 0 &&
	    ((ctx->enableLossless && codingType == NV_VIDEO_CodingH264) ||
	     ctx->raw_pixfmt != V4L2_PIX_FMT_YUV420M))
		enc_pool_free(ctx);

	if (ctx->pool_num > 0) {
		ret = ctx->enc->output_plane.setupPlane(V4L2_MEMORY_DMABUF, ctx->pool_num, false, false);
		TEST_ERROR(ret < 0, "Could not setup output plane", ret);
		if (ret >= 0) ctx->pool_active = true;
		else enc_pool_free(ctx);
	}
	if (!ctx->pool_active) {
		ret = ctx->enc->output_plane.setupPlane(V4L2_MEMORY_USERPTR, ctx->packets_num, false, true);
		TEST_ERROR(ret < 0, "Could not setup output plane", ret);
	}

	ret = ctx->enc->capture_plane.setupPlane(V4L2_MEMORY_MMAP, ctx->packets_num, true, false);
	TEST_ERROR(ret < 0, "Could not setup capture plane", ret);

	ret = ctx->enc->subscribeEvent(V4L2_EVENT_EOS,0,0);
	TEST_ERROR(ret < 0, "Could not subscribe EOS event", ret);

	ret = ctx->enc->output_plane.setStreamStatus(true);
	TEST_ERROR(ret < 0, "Error in output plane streamon", ret);

	ret = ctx->enc->capture_plane.setStreamStatus(true);
	TEST_ERROR(ret < 0, "Error in capture plane streamon", ret);


	ctx->enc->capture_plane.setDQThreadCallback(encoder_capture_plane_dq_callback);

	ctx->enc->capture_plane.startDQThread(ctx);

	// Enqueue all the empty capture plane buffers
	for (uint32_t i = 0; i < ctx->enc->capture_plane.getNumBuffers(); i++){
		struct v4l2_buffer v4l2_buf;
		struct v4l2_plane planes[MAX_PLANES];
		memset(&v4l2_buf, 0, sizeof(v4l2_buf));
		memset(planes, 0, MAX_PLANES * sizeof(struct v4l2_plane));

		v4l2_buf.index = i;
		v4l2_buf.m.planes = planes;

		ret = ctx->enc->capture_plane.qBuffer(v4l2_buf, NULL);
		TEST_ERROR(ret < 0, "Error while queueing buffer at capture plane", ret);

	}

	return ctx;
}


int nvmpi_encoder_pool_enabled(nvmpictx* ctx){

	return (ctx && ctx->pool_active) ? 1 : 0;
}

int nvmpi_encoder_put_frame_cuda(nvmpictx* ctx,void* cuda_ctx,void* cuda_stream,void* const planes[3],const int linesize[3],unsigned long timestamp){
	int ret;

	struct v4l2_buffer v4l2_buf;
	struct v4l2_plane vplanes[MAX_PLANES];
	NvBuffer *shared;
	int slot = -1;
	bool pushed = false;
	CUgraphicsResource resource = nullptr;
	EGLImageKHR image = EGL_NO_IMAGE_KHR;

	if (!ctx || !ctx->pool_active)
		return -1;

	if (ctx->enc->isInError())
		return -1;

	if (!enc_cuda_api_load())
		return -1;

	memset(&v4l2_buf, 0, sizeof(v4l2_buf));
	memset(vplanes, 0, sizeof(vplanes));
	v4l2_buf.m.planes = vplanes;

	/* Take a free slot. Slots come back through the output plane's
	 * dqBuffer once the encoder has consumed them (same backpressure
	 * as nvmpi_encoder_put_frame). */
	if (!ctx->pool_free->empty()) {
		slot = ctx->pool_free->front();
		ctx->pool_free->pop();
	} else {
		shared = nullptr;
		ret = ctx->enc->output_plane.dqBuffer(v4l2_buf, nullptr, &shared, -1);
		if (ret < 0 || !shared) {
			cout << "Error DQing buffer at output plane" << std::endl;
			return -1;
		}
		for (int i = 0; i < ctx->pool_num; i++) {
			if (ctx->pool_bufs[i] == shared) { slot = i; break; }
		}
		if (slot < 0) {
			cout << "Error: dequeued buffer is not a pool buffer" << std::endl;
			return -1;
		}
	}
	v4l2_buf.index = slot;
	v4l2_buf.m.planes = vplanes;

	enc_cuda_api& a = g_enc_cuda;

	/* The producer's work on the caller's stream must be complete
	 * before the copy reads the frame. This is a plain synchronize
	 * under the caller's context; the EGL mapping below runs under
	 * the pool's own context (see enc_cuda_api). */
	if (cuda_ctx) {
		if (a.pCuCtxPushCurrent((CUcontext) cuda_ctx) != CUDA_SUCCESS)
			goto fail;
		{
			CUresult sr = cuda_stream
				? a.pCuStreamSynchronize((CUstream) cuda_stream)
				: a.pCuCtxSynchronize();
			a.pCuCtxPopCurrent(nullptr);
			if (sr != CUDA_SUCCESS)
				goto fail;
		}
	}

	if (a.pCuCtxPushCurrent(a.own_ctx) != CUDA_SUCCESS)
		goto fail;
	pushed = true;

	image = ctx->pool_images[slot];
	if (image == EGL_NO_IMAGE_KHR) {
		image = NvEGLImageFromFd(a.display, ctx->pool_fds[slot]);
		if (image == EGL_NO_IMAGE_KHR) {
			std::cerr << "nvmpi: NvEGLImageFromFd failed" << std::endl;
			goto fail;
		}
		ctx->pool_images[slot] = image;
	}

	resource = ctx->pool_resources[slot];
	if (!resource) {
		if (a.pCuGraphicsEGLRegisterImage(&resource, image, CU_GRAPHICS_MAP_RESOURCE_FLAGS_NONE) != CUDA_SUCCESS) {
			std::cerr << "nvmpi: cuGraphicsEGLRegisterImage failed" << std::endl;
			goto fail;
		}
		ctx->pool_resources[slot] = resource;
	}

	{
		CUeglFrame eglframe;
		memset(&eglframe, 0, sizeof(eglframe));
		if (a.pCuGraphicsResourceGetMappedEglFrame(&eglframe, resource, 0, 0) != CUDA_SUCCESS ||
		    eglframe.frameType != CU_EGL_FRAME_TYPE_PITCH ||
		    eglframe.planeCount < 3) {
			std::cerr << "nvmpi: pool buffer did not map as 3 pitch planes" << std::endl;
			goto fail;
		}

		const uint32_t pw[3] = {ctx->width, (ctx->width + 1) / 2, (ctx->width + 1) / 2};
		const uint32_t ph[3] = {ctx->height, (ctx->height + 1) / 2, (ctx->height + 1) / 2};
		for (int pl = 0; pl < 3; pl++) {
			CUDA_MEMCPY2D m;
			memset(&m, 0, sizeof(m));
			m.srcMemoryType = CU_MEMORYTYPE_DEVICE;
			m.srcDevice = (CUdeviceptr) planes[pl];
			m.srcPitch = (size_t) linesize[pl];
			m.dstMemoryType = CU_MEMORYTYPE_DEVICE;
			m.dstDevice = (CUdeviceptr) eglframe.frame.pPitch[pl];
			m.dstPitch = ctx->pool_pitch[pl];
			m.WidthInBytes = pw[pl];
			m.Height = ph[pl];
			if (a.pCuMemcpy2D(&m) != CUDA_SUCCESS) {
				std::cerr << "nvmpi: pool copy failed" << std::endl;
				goto fail;
			}
		}

		/* The encoder reads the buffer through the V4L2 driver, not
		 * through CUDA: the copy must be finished, not just queued. */
		if (a.pCuCtxSynchronize() != CUDA_SUCCESS)
			goto fail;
	}

	/* The image and resource stay cached on the slot for the next
	 * frame; enc_pool_free releases them. */
	a.pCuCtxPopCurrent(nullptr);
	pushed = false;

	{
		NvBuffer* nb = ctx->pool_bufs[slot];
		nb->planes[0].bytesused = ctx->width * ctx->height;
		nb->planes[1].bytesused = ((ctx->width + 1) / 2) * ((ctx->height + 1) / 2);
		nb->planes[2].bytesused = ((ctx->width + 1) / 2) * ((ctx->height + 1) / 2);

		v4l2_buf.flags |= V4L2_BUF_FLAG_TIMESTAMP_COPY;
		v4l2_buf.timestamp.tv_usec = timestamp % 1000000;
		v4l2_buf.timestamp.tv_sec = timestamp / 1000000;

		ret = ctx->enc->output_plane.qBuffer(v4l2_buf, nb);
		if (ret < 0) {
			cout << "Error while queueing buffer at output plane" << std::endl;
			return -1;
		}
	}

	return 0;

fail:
	/* Anything already cached on the slot stays cached (it is
	 * valid); enc_pool_free releases it. */
	if (pushed) a.pCuCtxPopCurrent(nullptr);
	ctx->pool_free->push(slot);
	return -1;
}

int nvmpi_encoder_put_frame(nvmpictx* ctx,nvFrame* frame){
	int ret;

	struct v4l2_buffer v4l2_buf;
	struct v4l2_plane planes[MAX_PLANES];
	NvBuffer *nvBuffer;

	/* Pool-mode encoders take CUDA frames only
	 * (nvmpi_encoder_put_frame_cuda). */
	if (ctx->pool_active)
		return -1;

	memset(&v4l2_buf, 0, sizeof(v4l2_buf));
	memset(planes, 0, sizeof(planes));

	v4l2_buf.m.planes = planes;

	if(ctx->enc->isInError())
		return -1;

	if(ctx->index < ctx->enc->output_plane.getNumBuffers()){

		nvBuffer=ctx->enc->output_plane.getNthBuffer(ctx->index);
		v4l2_buf.index = ctx->index ;
		ctx->index++;

	}else{
		ret = ctx->enc->output_plane.dqBuffer(v4l2_buf, &nvBuffer, NULL, -1);
		if (ret < 0) {
			cout << "Error DQing buffer at output plane" << std::endl;
			return false;
		}

	}

	memcpy(nvBuffer->planes[0].data,frame->payload[0],frame->payload_size[0]);
	memcpy(nvBuffer->planes[1].data,frame->payload[1],frame->payload_size[1]);
	memcpy(nvBuffer->planes[2].data,frame->payload[2],frame->payload_size[2]);
	nvBuffer->planes[0].bytesused=frame->payload_size[0];
	nvBuffer->planes[1].bytesused=frame->payload_size[1];
	nvBuffer->planes[2].bytesused=frame->payload_size[2];

	v4l2_buf.flags |= V4L2_BUF_FLAG_TIMESTAMP_COPY;
	v4l2_buf.timestamp.tv_usec = frame->timestamp % 1000000;
	v4l2_buf.timestamp.tv_sec = frame->timestamp / 1000000;

	ret = ctx->enc->output_plane.qBuffer(v4l2_buf, NULL);
	TEST_ERROR(ret < 0, "Error while queueing buffer at output plane", ret);

	return 0;
}

int nvmpi_encoder_get_packet(nvmpictx* ctx,nvPacket* packet){

	int ret,packet_index;

	if(ctx->packet_pools->empty())
		return -1;

	packet_index= ctx->packet_pools->front();

	auto ts = ctx->timestamp[packet_index];
	auto size = ctx->packets_size[packet_index];
	if((ts > 0) && (size == 0)) // Old packet, but 0-0 skip!
	{
		return -1;
	}

	packet->payload=ctx->packets[packet_index];
	packet->pts=ts;

	packet->payload_size=size;
	if(ctx->packets_keyflag[packet_index])
		packet->flags|= 0x0001;//AV_PKT_FLAG_KEY 0x0001
	ctx->packets_size[packet_index] = 0; // mark as readed
	ctx->packet_pools->pop();
	return 0;
}

int nvmpi_encoder_close(nvmpictx* ctx){

	ctx->enc->capture_plane.stopDQThread();
	ctx->enc->capture_plane.waitForDQThread(1000);
	delete ctx->enc;
	enc_pool_free(ctx);
	delete ctx->packet_pools;
	delete ctx;
}
