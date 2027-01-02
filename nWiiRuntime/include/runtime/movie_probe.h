#pragma once
#include <cstdint>
namespace nwii::runtime {
struct CPUContext;
// Opt-in (NWII_MOVIE_PROBE) record of what each Bink movie is doing. Called by
// the guest CPU thread at the points add_movie_probes.py marks.
enum MovieEvent { kMovieDecode, kMovieWait, kMovieBufferBusy, kMoviePlayerPaused, kMoviePause, kMovieGoto };
void movie_probe(CPUContext& ctx, unsigned event);
}
