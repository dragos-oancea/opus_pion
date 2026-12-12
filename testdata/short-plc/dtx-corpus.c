/* SPDX-FileCopyrightText: 2026 The Pion community <https://pion.ly>
 * SPDX-License-Identifier: MIT */
/* Generic pinned libopus, -O2 -ffp-contract=off; see EXACTNESS.md.
 *
 * DTX streams: speech, a long silence during which the encoder sends
 * TOC-only packets, then speech again. Each stream is decoded once without
 * losses, once with losses inside and right after the silence, and once with
 * two pairs of packets joined into two-frame packets by the repacketizer:
 * the last regular packet with the first TOC-only one, and the last TOC-only
 * packet with the first speech packet. Every step records its final range and
 * an FNV-1a 64 hash of the PCM. */
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include "opus.h"

#define FORCE_MODE 11002
#define SILK 1000
#define HYBRID 1001
#define CELT 1002
#define STEPS 50

static void check(int result) {
    if (result<0) { fprintf(stderr,"%s\n",opus_strerror(result)); exit(1); }
}

struct profile { int mode, bandwidth, ms; };

static const struct profile profiles[]={
    {SILK,  OPUS_BANDWIDTH_NARROWBAND, 20},
    {SILK,  OPUS_BANDWIDTH_WIDEBAND,   10},
    {SILK,  OPUS_BANDWIDTH_WIDEBAND,   20},
    {SILK,  OPUS_BANDWIDTH_WIDEBAND,   40},
    {SILK,  OPUS_BANDWIDTH_WIDEBAND,   60},
    {HYBRID,OPUS_BANDWIDTH_FULLBAND,   20},
    {CELT,  OPUS_BANDWIDTH_FULLBAND,   20},
    {CELT,  OPUS_BANDWIDTH_FULLBAND,   10},
};
#define PROFILES ((int)(sizeof(profiles)/sizeof(profiles[0])))

static int silent(int step) { return step>=8 && step<38; }

/* Losses: two inside the silence and the first packet after it. */
static int lost(int plan, int step) { return plan && (step==20 || step==30 || step==38); }

static float sample(int step, int position, int channel) {
    if (silent(step)) return 0.f;
    double t=position/48000.0;
    double f0=135.0+30.0*sin(2*M_PI*0.6*t)+channel*8.0;
    double phase=2*M_PI*f0*t, v=0;
    for (int h=1;h<=10;h++) v+=sin(h*phase+0.25*h)/(h*h*0.4+1.0);
    double envelope=0.4+0.6*pow(sin(2*M_PI*2.2*t+0.3),2);
    unsigned noise=(unsigned)position*1103515245u+12345u+channel*977u;
    return (float)(0.2*envelope*v+0.003*(((int)(noise>>16)&1023)-512)/512.0);
}

static unsigned long long fnv1a(const opus_int16 *pcm, int count) {
    unsigned long long hash=0xcbf29ce484222325ull;
    for (int i=0;i<count;i++) {
        unsigned short v=(unsigned short)pcm[i];
        hash=(hash^(v&0xff))*0x100000001b3ull;
        hash=(hash^(v>>8))*0x100000001b3ull;
    }
    return hash;
}

static void run(int index, int plan, int encChannels, int decChannels, int rate) {
    const struct profile *p=&profiles[index];
    int error, frame=48*p->ms;
    static unsigned char packets[STEPS][1275]; int sizes[STEPS];
    OpusEncoder *enc=opus_encoder_create(48000,encChannels,OPUS_APPLICATION_VOIP,&error); check(error);
    check(opus_encoder_ctl(enc,FORCE_MODE,p->mode));
    check(opus_encoder_ctl(enc,OPUS_SET_BANDWIDTH(p->bandwidth)));
    check(opus_encoder_ctl(enc,OPUS_SET_BITRATE((p->mode==SILK ? 24000 : 48000)*encChannels)));
    check(opus_encoder_ctl(enc,OPUS_SET_DTX(1)));
    check(opus_encoder_ctl(enc,OPUS_SET_COMPLEXITY(10)));
    for (int step=0;step<STEPS;step++) {
        float input[2880*2];
        for (int j=0;j<frame;j++) for (int ch=0;ch<encChannels;ch++)
            input[j*encChannels+ch]=sample(step,step*frame+j,ch);
        sizes[step]=opus_encode_float(enc,input,frame,packets[step],1275); check(sizes[step]);
    }
    opus_encoder_destroy(enc);

    /* Plan 2 joins the packets before the first and the last TOC-only one. */
    int firstDTX=-1, lastDTX=-1;
    for (int step=0;step<STEPS;step++) if (sizes[step]==1) { if (firstDTX<0) firstDTX=step; lastDTX=step; }
    if (plan==2 && (firstDTX<1 || lastDTX+1>=STEPS)) { fprintf(stderr,"profile %d: no DTX run\n",index); exit(5); }

    OpusDecoder *dec=opus_decoder_create(rate,decChannels,&error); check(error);
    int duration=rate*p->ms/1000;
    printf("{\"profile\":%d,\"plan\":%d,\"encoderChannels\":%d,\"channels\":%d,\"rate\":%d,\"steps\":[",
        index,plan,encChannels,decChannels,rate);
    for (int step=0;step<STEPS;step++) {
        unsigned char joined[2*1275+8]; static opus_int16 out[5760*2];
        const unsigned char *data=packets[step]; int bytes=sizes[step], samples=duration;
        if (plan==2 && (step==firstDTX-1 || step==lastDTX)) {
            OpusRepacketizer *rp=opus_repacketizer_create();
            check(opus_repacketizer_cat(rp,packets[step],sizes[step]));
            check(opus_repacketizer_cat(rp,packets[step+1],sizes[step+1]));
            bytes=opus_repacketizer_out(rp,joined,sizeof(joined)); check(bytes);
            opus_repacketizer_destroy(rp);
            data=joined; samples=2*duration;
        }
        int loss=lost(plan==1,step);
        int n=opus_decode(dec,loss?NULL:data,loss?0:bytes,out,samples,0); check(n);
        if (n!=samples) { fprintf(stderr,"profile %d step %d: %d samples\n",index,step,n); exit(3); }
        opus_uint32 range; check(opus_decoder_ctl(dec,OPUS_GET_FINAL_RANGE(&range)));
        printf("%s{\"packet\":\"",step?",":"");
        if (!loss) for (int i=0;i<bytes;i++) printf("%02x",data[i]);
        printf("\",\"samples\":%d,\"range\":%u,\"hash\":\"%016llx\"}",n,range,
            (unsigned long long)fnv1a(out,n*decChannels));
        if (samples==2*duration) step++;
    }
    printf("]}");
    opus_decoder_destroy(dec);
}

int main(void) {
    int rates[]={8000,12000,16000,24000,48000}, first=1;
    printf("{\"pin\":\"22244de5a79bd1d6d623c32e72bf1954b56235be\",\"cases\":[");
    for (int profile=0;profile<PROFILES;profile++) for (int plan=0;plan<3;plan++)
        for (int enc=1;enc<=2;enc++) for (int dec=1;dec<=2;dec++) for (int r=0;r<5;r++) {
            if (!first) putchar(',');
            first=0;
            run(profile,plan,enc,dec,rates[r]);
        }
    puts("]}");
    return 0;
}
