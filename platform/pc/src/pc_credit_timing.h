#ifndef VH_PC_CREDIT_TIMING_H
#define VH_PC_CREDIT_TIMING_H

static inline unsigned char PC_CreditLight(double time, double duration) {
    double remaining = duration - time;
    double edge = time < remaining ? time : remaining;
    if (!(edge > 0)) return 0;
    if (edge >= 1.0) return 255;
    return (unsigned char)(255.0 * edge * edge * (3.0 - 2.0 * edge) + 0.5);
}

#endif
