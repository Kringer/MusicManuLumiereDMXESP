#pragma once
#include <stdint.h>
#include <string.h>

// Include after Patch. Only the Arduino loop reads and writes this history.
class DmxHistory {
    struct Bucket {
        uint32_t stamp, packets, frames, errors;
        uint16_t samples, lit, changes, intervals, colors[10], hits[16];
    };
    Bucket seconds[60], minutes[60], days[288];
    uint32_t last, packets, frames, errors;
    uint8_t prior[16], group[16];
    bool started;

    static uint8_t family(int r, int g, int b) {
        int high = r>g ? r : g, low = r<g ? r : g;
        if (b>high) high=b;
        if (b<low) low=b;
        if (!high) return 0;
        int range=high-low;
        if (range*100<=high*16) return 9;
        float hue = high==r ? (g-b)*60.f/range :
                    high==g ? 120+(b-r)*60.f/range : 240+(r-g)*60.f/range;
        if (hue<0) hue+=360;
        return hue<15||hue>=345?1:hue<45?2:hue<75?3:hue<165?4:
               hue<200?5:hue<255?6:hue<290?7:8;
    }

    template<class T>
    static void add(T& dst, const Bucket& src) {
        dst.samples+=src.samples; dst.lit+=src.lit;
        dst.changes+=src.changes; dst.intervals+=src.intervals;
        dst.packets+=src.packets; dst.frames+=src.frames; dst.errors+=src.errors;
        for(int i=1;i<10;i++) dst.colors[i]+=src.colors[i];
        for(int i=0;i<16;i++) dst.hits[i]+=src.hits[i];
    }
    template<size_t N>
    static void push(Bucket (&ring)[N], uint32_t stamp, const Bucket& sample) {
        Bucket& b=ring[stamp%N];
        if(b.stamp!=stamp) { b={}; b.stamp=stamp; }
        add(b,sample);
    }
public:
    struct Totals {
        uint32_t samples, lit, changes, intervals, packets, frames, errors;
        uint32_t colors[10], hits[16];
    };
    uint16_t addresses[16];
    int count;

    void reset(const Patch& patch) {
        memset(this,0,sizeof(*this));
        // Spots sharing a master dimmer belong to a single bar.
        for(int i=0;i<16 && patch.spots[i].r;i++) {
            const auto& v=patch.spots[i];
            int j=0;
            if(v.dimmer) {
                for(;j<i;j++) if(patch.spots[j].dimmer==v.dimmer) break;
            }
            if(v.dimmer && j<i) group[i]=group[j];
            else {
                group[i]=count;
                addresses[count++]=v.dimmer?v.dimmer:v.r;
            }
        }
    }

    void sample(uint32_t sec, const Patch& patch, const uint8_t* dmx,
                uint32_t rx, uint32_t tx, uint32_t err) {
        if(started && sec==last) return;
        Bucket b={};
        b.samples=1;
        if(started && sec-last==1) {
            b.intervals=1;
            b.packets=rx-packets; b.frames=tx-frames; b.errors=err-errors;
        }
        for(int i=0;i<16 && patch.spots[i].r;i++) {
            const auto& v=patch.spots[i];
            int white=v.w?dmx[v.w-1]:0, master=v.dimmer?dmx[v.dimmer-1]:255;
            auto mix=[&](int ch,int weight) {
                int value=dmx[ch-1]*100+white*weight;
                if(value>25500) value=25500;
                return (value*master+12750)/25500;
            };
            uint8_t c=family(mix(v.r,100),mix(v.g,v.dimmer?84:100),mix(v.b,v.dimmer?62:100));
            if(c) { ++b.colors[c]; b.hits[group[i]]=1; b.lit=1; }
            if(b.intervals && prior[i]!=c) b.changes=1;
            prior[i]=c;
        }
        push(seconds,sec,b);
        push(minutes,sec/60,b);
        push(days,sec/300,b);
        started=true; last=sec; packets=rx; frames=tx; errors=err;
    }

    Totals read(uint32_t sec, uint32_t period) const {
        Totals result={};
        const Bucket* ring=period==60?seconds:period==3600?minutes:days;
        uint32_t slots=period==86400?288:60;
        uint32_t stamp=sec/(period/slots);
        for(uint32_t i=0;i<slots;i++)
            if(stamp-ring[i].stamp<slots) add(result,ring[i]);
        return result;
    }
};
static_assert(sizeof(DmxHistory)<=32*1024,"History RAM budget exceeded");
