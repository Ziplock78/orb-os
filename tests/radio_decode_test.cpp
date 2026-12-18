// Decode a real MP3 stream capture with Helix and run it through the device's resampler.
// g++ -std=c++17 -O2 -Isrc -I<libhelix>/src tests/radio_decode_test.cpp <libhelix sources> -o t && ./t in.mp3 out.wav
#include "radio_resample.h"
#include "MP3DecoderHelix.h"
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <vector>
using namespace libhelix;
static radio_resample::Resampler rs; static std::vector<int16_t> pcm16; static int srate = 0, chans = 0; static size_t decodedFrames = 0;
static void flush() { for (int i = 0; i < rs.nOut * 2; ++i) pcm16.push_back(rs.out[i]); }
static void onPcm(MP3FrameInfo &i, short *p, size_t len, void *) { srate = i.samprate; chans = i.nChans; decodedFrames += len / i.nChans; rs.feed(p, len / i.nChans, i.nChans, i.samprate, flush); }
int main(int argc, char **argv) {
    FILE *f = fopen(argv[1], "rb"); if (!f) return 2;
    MP3DecoderHelix dec; dec.setDataCallback(onPcm); dec.begin();
    uint8_t buf[1024]; size_t n; while ((n = fread(buf, 1, sizeof buf, f)) > 0) dec.write(buf, n);
    dec.end(); fclose(f); flush();
    double e = 0; int pk = 0; for (size_t i = 0; i < pcm16.size(); ++i) { e += (double)pcm16[i] * pcm16[i]; pk = std::max(pk, std::abs((int)pcm16[i])); }
    const double secs = pcm16.size() / 2.0 / 16000.0;
    printf("in: %d Hz, %d ch, %.2f s decoded; out: %.2f s at 16 kHz, rms %.0f, peak %d\n", srate, chans, decodedFrames / (double)srate, secs, sqrt(e / pcm16.size()), pk);
    if (argc > 2) { FILE *w = fopen(argv[2], "wb"); uint32_t db = pcm16.size() * 2, riff = 36 + db, r = 16000, br = r * 4, sx = 16; uint16_t fm = 1, ch = 2, ba = 4, b = 16;
        fwrite("RIFF",1,4,w); fwrite(&riff,4,1,w); fwrite("WAVEfmt ",1,8,w); fwrite(&sx,4,1,w); fwrite(&fm,2,1,w); fwrite(&ch,2,1,w); fwrite(&r,4,1,w); fwrite(&br,4,1,w); fwrite(&ba,2,1,w); fwrite(&b,2,1,w); fwrite("data",1,4,w); fwrite(&db,4,1,w); fwrite(pcm16.data(),2,pcm16.size(),w); fclose(w); }
    return (srate > 0 && secs > 3 && fabs(secs - decodedFrames / (double)srate) < 0.2) ? 0 : 1;
}
extern "C" {
void *helix_malloc(size_t n) { return malloc(n); }
void *helix_calloc(size_t n, size_t s) { return calloc(n, s); }
void helix_free(void *p) { free(p); }
}
