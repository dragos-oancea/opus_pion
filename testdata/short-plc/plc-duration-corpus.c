/* SPDX-FileCopyrightText: 2026 The Pion community <https://pion.ly>
 * SPDX-License-Identifier: MIT */
/* Generic pinned libopus, -O2 -ffp-contract=off; see EXACTNESS.md.
 *
 * Concealment of any multiple of 2.5 ms: each sequence decodes packets and
 * conceals three gaps of the given durations, with recovery packets between
 * them. Every step records its final range and an FNV-1a 64 hash of the PCM. */
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include "opus.h"

#define FORCE_MODE 11002
#define SILK 1000
#define HYBRID 1001
#define CELT 1002
#define PACKETS 9

static void check(int result) {
    if (result<0) { fprintf(stderr,"%s\n",opus_strerror(result)); exit(1); }
}

struct profile { int mode, bandwidth, tenth_ms; };

static const struct profile profiles[]={
    {SILK,  OPUS_BANDWIDTH_NARROWBAND, 200},
    {SILK,  OPUS_BANDWIDTH_WIDEBAND,   100},
    {SILK,  OPUS_BANDWIDTH_WIDEBAND,   200},
    {SILK,  OPUS_BANDWIDTH_WIDEBAND,   600},
    {HYBRID,OPUS_BANDWIDTH_FULLBAND,   100},
    {HYBRID,OPUS_BANDWIDTH_FULLBAND,   200},
    {HYBRID,OPUS_BANDWIDTH_FULLBAND,   400},
    {CELT,  OPUS_BANDWIDTH_FULLBAND,   200},
    {CELT,  OPUS_BANDWIDTH_FULLBAND,    50},
    {CELT,  OPUS_BANDWIDTH_FULLBAND,    25},
};
#define PROFILES ((int)(sizeof(profiles)/sizeof(profiles[0])))

/* Gap durations in tenths of a millisecond, three per sequence. */
static const int gaps[][3]={
    {25,75,125},
    {50,150,250},
    {300,450,600},
    {175,400,1200},
};
#define SEQUENCES ((int)(sizeof(gaps)/sizeof(gaps[0])))

static float sample(int position, int channel) {
    double t=position/48000.0;
    double f0=140.0+30.0*sin(2*M_PI*0.6*t)+channel*9.0;
    double phase=2*M_PI*f0*t, v=0;
    for (int h=1;h<=10;h++) v+=sin(h*phase+0.2*h)/(h*h*0.4+1.0);
    double envelope=0.4+0.6*pow(sin(2*M_PI*2.1*t+0.3),2);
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

static int first_step=1;

static void step(OpusDecoder *dec, int channels, char action, const unsigned char *data, int bytes, int samples) {
    static opus_int16 out[5760*2];
    int n=opus_decode(dec,data,bytes,out,samples,0); check(n);
    if (n!=samples) { fprintf(stderr,"%c: %d of %d samples\n",action,n,samples); exit(3); }
    opus_uint32 range; check(opus_decoder_ctl(dec,OPUS_GET_FINAL_RANGE(&range)));
    printf("%s{\"action\":\"%c\",\"packet\":\"",first_step?"":",",action);
    first_step=0;
    for (int i=0;i<bytes;i++) printf("%02x",data[i]);
    printf("\",\"samples\":%d,\"range\":%u,\"hash\":\"%016llx\"}",n,range,
        (unsigned long long)fnv1a(out,n*channels));
}

static void run(int index, int sequence, int encChannels, int decChannels, int rate) {
    const struct profile *p=&profiles[index];
    int error, frame=48*p->tenth_ms/10;
    unsigned char packets[PACKETS][1275]; int sizes[PACKETS];
    OpusEncoder *enc=opus_encoder_create(48000,encChannels,OPUS_APPLICATION_AUDIO,&error); check(error);
    check(opus_encoder_ctl(enc,FORCE_MODE,p->mode));
    check(opus_encoder_ctl(enc,OPUS_SET_BANDWIDTH(p->bandwidth)));
    check(opus_encoder_ctl(enc,OPUS_SET_BITRATE((p->mode==SILK ? 24000 : 48000)*encChannels)));
    check(opus_encoder_ctl(enc,OPUS_SET_COMPLEXITY(10)));
    for (int i=0;i<PACKETS;i++) {
        float input[2880*2];
        for (int j=0;j<frame;j++) for (int ch=0;ch<encChannels;ch++)
            input[j*encChannels+ch]=sample(i*frame+j,ch);
        sizes[i]=opus_encode_float(enc,input,frame,packets[i],1275); check(sizes[i]);
    }
    opus_encoder_destroy(enc);

    OpusDecoder *dec=opus_decoder_create(rate,decChannels,&error); check(error);
    int duration=rate*p->tenth_ms/10000;
    printf("{\"profile\":%d,\"sequence\":%d,\"encoderChannels\":%d,\"channels\":%d,\"rate\":%d,\"steps\":[",
        index,sequence,encChannels,decChannels,rate);
    first_step=1;
    /* D D D P D D P D D P D D */
    int packet=0;
    for (int i=0;i<3;i++,packet++) step(dec,decChannels,'D',packets[packet],sizes[packet],duration);
    for (int gap=0;gap<3;gap++) {
        step(dec,decChannels,'P',NULL,0,rate*gaps[sequence][gap]/10000);
        for (int i=0;i<2;i++,packet++) step(dec,decChannels,'D',packets[packet],sizes[packet],duration);
    }
    printf("]}");
    opus_decoder_destroy(dec);
}

int main(void) {
    int rates[]={8000,12000,16000,24000,48000}, first=1;
    printf("{\"pin\":\"22244de5a79bd1d6d623c32e72bf1954b56235be\",\"cases\":[");
    for (int profile=0;profile<PROFILES;profile++) for (int sequence=0;sequence<SEQUENCES;sequence++)
        for (int enc=1;enc<=2;enc++) for (int dec=1;dec<=2;dec++) for (int r=0;r<5;r++) {
            if (!first) putchar(',');
            first=0;
            run(profile,sequence,enc,dec,rates[r]);
        }
    puts("]}");
    return 0;
}
