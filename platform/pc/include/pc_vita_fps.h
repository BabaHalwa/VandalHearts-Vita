#ifndef VH_PC_VITA_FPS_H
#define VH_PC_VITA_FPS_H

typedef struct {
    float rotation[3][3], translation[3];
    float focal, offsetX, offsetY;
    int yaw, pitch;
} PcFpsCamera;

extern int g_pcTargetFps, g_pcFpsDiag;
enum {
    PC_FPS_TERRAIN = 1, PC_FPS_CURSOR = 2, PC_FPS_UNIT = 4, PC_FPS_CEL = 8,
    PC_FPS_EFFECT = 16, PC_FPS_UI = 32, PC_FPS_DIALOGUE = 64, PC_FPS_CUTSCENE = 128,
    PC_FPS_COMBAT = 256, PC_FPS_TRANSFORM = 512, PC_FPS_BLEND = 1024, PC_FPS_CAMERA = 2048,
    PC_FPS_SCREEN_SPACE = 4096
};
void PC_FpsObject(unsigned slot, unsigned function, unsigned category);
void PC_FpsMarkUnit(void *bucket);
void PC_FpsReadCamera(PcFpsCamera *camera);
void PC_FpsReadTerrainDepths(unsigned short depth[4]);
void PC_FpsAddTerrainPrim(void *bucket, void *packet, const void *tile, unsigned face);
void PC_FpsEngineTick(const PcFpsCamera *camera, int nextY, unsigned scope,
                      unsigned category, const char *blocked);
void PC_FpsWaitForOriginalTick(double deadline, double vblankMs, int eligible);
void PC_FpsNoteLimiter(unsigned elapsedMs);
#ifdef VH_VITA_RC1
void PC_FpsResetPresentation(void);
#endif

#endif
