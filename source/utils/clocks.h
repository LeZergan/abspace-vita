#ifndef SOLOADER_CLOCKS_H
#define SOLOADER_CLOCKS_H

// Fixed, battery-first clocks: ARM 333 / GPU 111 / bus 111 / xbar 111.
// The bus is the only knob to raise (to 166) if perf.log on hardware shows
// missed 60 Hz frames.  Change ABSPACE_BUS_MHZ, nothing else.
#ifndef ABSPACE_BUS_MHZ
#define ABSPACE_BUS_MHZ 111
#endif

#ifdef __cplusplus
extern "C" {
#endif
void clocks_apply(void);
#ifdef __cplusplus
}
#endif
#endif
