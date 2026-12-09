#ifndef GSB_WAVELET_COMPAT_HPP
#define GSB_WAVELET_COMPAT_HPP

#include <wavelet/wavelet.hpp>
namespace gsb {
using wavelet::Boundary;
using wavelet::BoundaryMode;
using wavelet::Decomposition1D;
using wavelet::Decomposition2D;
using wavelet::FilterBank;
using wavelet::Filters;
using wavelet::WaveletError;
using wavelet::WaveletTransform;
using wavelet::decompose1d;
using wavelet::decompose2d;
using wavelet::reconstruct1d;
using wavelet::reconstruct2d;
} // namespace gsb

#endif
