#ifndef VH_PC_VITA_VIDEO_H
#define VH_PC_VITA_VIDEO_H

int PC_VitaVideoOpen(int lba);
/* Keep the current picture while the next frame is pending. Zero requests MDEC fallback. */
int PC_VitaVideoStep(int frame, int subtick);
void PC_VitaVideoClose(void);
void PC_VitaVideoPresented(void);
void PC_VitaVideoPresentFailed(void);
int PC_GpuVitaMovieUpload(const unsigned char *nv12, int w, int h);
void PC_GpuVitaMovieClear(void);

#endif
