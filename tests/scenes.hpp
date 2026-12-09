#pragma once

#include "gsb/gsb.hpp"

#include <array>
#include <cmath>
#include <vector>

namespace gsb_test {

using namespace gsb;

inline NurbsSurface makeUnitPlane(int degree = 2, double z = 0.0) {
    NurbsSurface surface;
    surface.degreeU = degree;
    surface.degreeV = degree;
    surface.controlU = degree + 1;
    surface.controlV = degree + 1;
    for (int i = 0; i <= degree; ++i) {
        surface.knotsU.push_back(0.0);
        surface.knotsV.push_back(0.0);
    }
    for (int i = 0; i <= degree; ++i) {
        surface.knotsU.push_back(1.0);
        surface.knotsV.push_back(1.0);
    }
    surface.weights.assign(static_cast<size_t>(surface.controlU * surface.controlV), 1.0);
    for (int i = 0; i < surface.controlU; ++i) {
        for (int j = 0; j < surface.controlV; ++j) {
            surface.controlPoints.push_back(
                Vec3{static_cast<double>(i) / degree,
                     static_cast<double>(j) / degree, z});
        }
    }
    return surface;
}

inline NurbsSurface makeGrazingPlane(double epsilon = 1.0e-3) {
    NurbsSurface surface;
    surface.degreeU = 1;
    surface.degreeV = 1;
    surface.controlU = 2;
    surface.controlV = 2;
    surface.knotsU = {0.0, 0.0, 1.0, 1.0};
    surface.knotsV = {0.0, 0.0, 1.0, 1.0};
    surface.weights = {1.0, 1.0, 1.0, 1.0};
    const double low = -0.5 * epsilon;
    const double high = 0.5 * epsilon;
    surface.controlPoints = {
        Vec3{0.0, 0.0, low}, Vec3{0.0, 1.0, high},
        Vec3{1.0, 0.0, low}, Vec3{1.0, 1.0, high}};
    return surface;
}

inline NurbsSurface makeRingSurface(double radius = 0.20, double coefficient = 10.0,
                                   bool addHoleTrim = false) {
    NurbsSurface surface;
    surface.degreeU = surface.degreeV = 2;
    surface.controlU = surface.controlV = 3;
    surface.knotsU = surface.knotsV = {0.0, 0.0, 0.0, 1.0, 1.0, 1.0};
    surface.weights.assign(9, 1.0);
    const double xy[3] = {0.0, 0.5, 1.0};
    const double hump[3] = {0.25, -0.25, 0.25};
    const double constant = -radius * radius;
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            surface.controlPoints.push_back(
                Vec3{xy[i], xy[j], coefficient * (hump[i] + hump[j] + constant)});
        }
    }
    if (addHoleTrim) {
        TrimLoop outer;
        outer.points = {{0.0, 0.0}, {1.0, 0.0}, {1.0, 1.0}, {0.0, 1.0}};
        TrimLoop hole;
        hole.points = {{0.62, 0.42}, {0.78, 0.42}, {0.78, 0.58}, {0.62, 0.58}};
        surface.trimLoops = {outer, hole};
    }
    return surface;
}

inline NurbsSurface makeSaddleSurface(double coefficient = 10.0) {
    NurbsSurface surface;
    surface.degreeU = surface.degreeV = 2;
    surface.controlU = surface.controlV = 3;
    surface.knotsU = surface.knotsV = {0.0, 0.0, 0.0, 1.0, 1.0, 1.0};
    surface.weights.assign(9, 1.0);
    const double xy[3] = {0.0, 0.5, 1.0};
    const double hump[3] = {0.25, -0.25, 0.25};
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            surface.controlPoints.push_back(
                Vec3{xy[i], xy[j], coefficient * (hump[i] - hump[j])});
        }
    }
    return surface;
}

inline NurbsSurface makeContactSurface(double coefficient = 10.0) {
    NurbsSurface surface;
    surface.degreeU = surface.degreeV = 2;
    surface.controlU = surface.controlV = 3;
    surface.knotsU = surface.knotsV = {0.0, 0.0, 0.0, 1.0, 1.0, 1.0};
    surface.weights.assign(9, 1.0);
    const double xy[3] = {0.0, 0.5, 1.0};
    const double hump[3] = {0.25, -0.25, 0.25};
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            surface.controlPoints.push_back(
                Vec3{xy[i], xy[j], coefficient * (hump[i] + hump[j])});
        }
    }
    return surface;
}

inline long long binomialInt(int n, int k) {
    if (k < 0 || k > n) return 0;
    long long result = 1;
    for (int i = 1; i <= k; ++i) result = result * (n - k + i) / i;
    return result;
}

inline std::vector<double> bernsteinCoefficients(const std::vector<double>& monomial, int degree) {
    std::vector<double> coefficients(static_cast<size_t>(degree + 1), 0.0);
    for (int k = 0; k <= degree; ++k) {
        double value = 0.0;
        for (int m = 0; m <= std::min(degree, static_cast<int>(monomial.size()) - 1); ++m) {
            if (m > k) continue;
            value += monomial[static_cast<size_t>(m)] *
                     static_cast<double>(binomialInt(k, m)) /
                     static_cast<double>(binomialInt(degree, m));
        }
        coefficients[static_cast<size_t>(k)] = value;
    }
    return coefficients;
}

inline NurbsSurface makeCuspSurface(double coefficient = 2.0) {
    NurbsSurface surface;
    surface.degreeU = 3;
    surface.degreeV = 2;
    surface.controlU = 4;
    surface.controlV = 3;
    for (int i = 0; i <= 3; ++i) surface.knotsU.push_back(0.0);
    for (int i = 0; i <= 3; ++i) surface.knotsU.push_back(1.0);
    for (int i = 0; i <= 2; ++i) surface.knotsV.push_back(0.0);
    for (int i = 0; i <= 2; ++i) surface.knotsV.push_back(1.0);
    surface.weights.assign(12, 1.0);
    const std::vector<double> uPolynomial = {0.125, -0.75, 1.5, -1.0};
    const std::vector<double> vPolynomial = {0.25, -1.0, 1.0};
    const std::vector<double> uZ = bernsteinCoefficients(uPolynomial, 3);
    const std::vector<double> vZ = bernsteinCoefficients(vPolynomial, 2);
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 3; ++j) {
            const double x = static_cast<double>(i) / 3.0;
            const double y = static_cast<double>(j) / 2.0;
            const double z = coefficient * (uZ[static_cast<size_t>(i)] +
                                             vZ[static_cast<size_t>(j)]);
            surface.controlPoints.push_back(Vec3{x, y, z});
        }
    }
    return surface;
}

inline NurbsSurface makeHighOrderRationalPlane(bool tilted) {
    NurbsSurface surface;
    surface.degreeU = surface.degreeV = 5;
    surface.controlU = surface.controlV = 12;
    surface.knotsU.assign(6, 0.0);
    const std::vector<double> internal = {0.17, 0.33, 0.50, 0.50, 0.67, 0.83};
    surface.knotsU.insert(surface.knotsU.end(), internal.begin(), internal.end());
    surface.knotsU.insert(surface.knotsU.end(), 6, 1.0);
    surface.knotsV = surface.knotsU;
    const int count = surface.controlU * surface.controlV;
    surface.weights.reserve(static_cast<size_t>(count));
    for (int index = 0; index < count; ++index) {
        const double fraction = static_cast<double>(index) / static_cast<double>(count - 1);
        surface.weights.push_back(std::pow(10.0, -3.0 + 6.0 * fraction));
    }
    for (int i = 0; i < surface.controlU; ++i) {
        for (int j = 0; j < surface.controlV; ++j) {
            const double x = static_cast<double>(i) / (surface.controlU - 1);
            const double y = static_cast<double>(j) / (surface.controlV - 1);
            const double z = tilted ? 0.2 * (x - 0.5) : 0.0;
            surface.controlPoints.push_back(Vec3{x, y, z});
        }
    }
    return surface;
}

inline NurbsSurface makePoleSurface() {
    NurbsSurface surface;
    surface.degreeU = surface.degreeV = 2;
    surface.controlU = surface.controlV = 3;
    surface.knotsU = surface.knotsV = {0.0, 0.0, 0.0, 1.0, 1.0, 1.0};
    surface.weights.assign(9, 1.0);
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            const double x = static_cast<double>(i) / 2.0;
            const double y = static_cast<double>(j) / 2.0;
            const double z = y;
            if (j == 0) surface.controlPoints.push_back(Vec3{0.0, 0.0, 0.0});
            else surface.controlPoints.push_back(Vec3{x, y, z});
        }
    }
    return surface;
}

} // namespace gsb_test
