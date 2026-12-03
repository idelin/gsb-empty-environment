#include "cv2x/geography.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kEarthRadiusMetres = 6378137.0; // WGS-84 semi-major axis
constexpr double kDegreesPerMetreLat = 1.0 / 111320.0;
constexpr double kEpsilonMetres = 1e-6;

double toRadians(std::int32_t fixed) {
    return (static_cast<double>(fixed) / 1e7) * kPi / 180.0;
}

double metresPerDegreeLongitude(std::int32_t latitudeFixed) {
    const double lat = toRadians(latitudeFixed);
    const double c = std::cos(lat);
    return 111320.0 * std::max(std::abs(c), 1e-9);
}

bool rectangleContainsPoint(const cv2x::RectangularRegion& r,
                            const cv2x::GeoCoordinate& p) noexcept {
    if (p.latitude < r.southEast.latitude ||
        p.latitude > r.northWest.latitude) {
        return false;
    }

    if (r.northWest.longitude <= r.southEast.longitude) {
        return p.longitude >= r.northWest.longitude &&
               p.longitude <= r.southEast.longitude;
    }

    // Crosses the antimeridian: the rectangle is the union of
    // [NW.lon, 180] and [-180, SE.lon].
    return p.longitude >= r.northWest.longitude ||
           p.longitude <= r.southEast.longitude;
}

bool rectanglesContainPoint(const std::vector<cv2x::RectangularRegion>& rects,
                            const cv2x::GeoCoordinate& p) noexcept {
    for (const auto& r : rects) {
        if (rectangleContainsPoint(r, p)) {
            return true;
        }
    }
    return false;
}

std::int32_t clampLatitude(long double value) {
    long double v = value;
    if (v > 900000000.0L) {
        v = 900000000.0L;
    }
    if (v < -900000000.0L) {
        v = -900000000.0L;
    }
    return static_cast<std::int32_t>(v);
}

std::int32_t wrapLongitude(long double value) {
    const long double limit = 1800000000.0L;
    while (value > limit) {
        value -= 2.0L * limit;
    }
    while (value < -limit) {
        value += 2.0L * limit;
    }
    return static_cast<std::int32_t>(value);
}

std::int32_t midpointLongitude(const cv2x::RectangularRegion& rect) {
    const long double west = rect.northWest.longitude;
    const long double east = rect.southEast.longitude;
    if (west <= east) {
        return static_cast<std::int32_t>((west + east) / 2.0L);
    }
    // Antimeridian-crossing rectangle: measure the span eastwards through
    // 180 degrees and then wrap back into the signed longitude range.
    const long double limit = 1800000000.0L;
    const long double mid = west + ((east + 2.0L * limit) - west) / 2.0L;
    return wrapLongitude(mid);
}

bool regionIsSubsetOfCountryAndRegions(
    const cv2x::IdentifiedRegion& parent,
    const cv2x::IdentifiedRegion& child) {
    if (parent.country != child.country) {
        return false;
    }
    if (child.kind == cv2x::IdentifiedRegion::Kind::CountryOnly) {
        return false; // broader than any region-specific parent
    }

    if (child.kind == cv2x::IdentifiedRegion::Kind::CountryAndRegions) {
        for (std::uint8_t region : child.regions) {
            if (std::find(parent.regions.begin(), parent.regions.end(), region) ==
                parent.regions.end()) {
                return false;
            }
        }
        return true;
    }

    // Child is CountryAndSubregions.  A CountryAndRegions parent grants every
    // subregion within each listed region, so only the region set matters.
    for (const auto& entry : child.regionAndSubregions) {
        if (std::find(parent.regions.begin(), parent.regions.end(), entry.region) ==
            parent.regions.end()) {
            return false;
        }
    }
    return true;
}

bool regionIsSubsetOfCountryAndSubregions(
    const cv2x::IdentifiedRegion& parent,
    const cv2x::IdentifiedRegion& child) {
    if (parent.country != child.country) {
        return false;
    }
    if (child.kind == cv2x::IdentifiedRegion::Kind::CountryOnly) {
        return false;
    }
    if (child.kind == cv2x::IdentifiedRegion::Kind::CountryAndRegions) {
        return false; // grants all subregions, broader than an explicit set
    }

    for (const auto& childEntry : child.regionAndSubregions) {
        const auto it = std::find_if(
            parent.regionAndSubregions.begin(),
            parent.regionAndSubregions.end(),
            [&](const cv2x::RegionAndSubregions& p) {
                return p.region == childEntry.region;
            });
        if (it == parent.regionAndSubregions.end()) {
            return false;
        }
        for (std::uint16_t sub : childEntry.subregions) {
            if (std::find(it->subregions.begin(), it->subregions.end(), sub) ==
                it->subregions.end()) {
                return false;
            }
        }
    }
    return true;
}

} // namespace

namespace cv2x {

bool isValidGeoCoordinate(const GeoCoordinate& c) noexcept {
    return c.latitude >= -900000000 && c.latitude <= 900000000 &&
           c.longitude >= -1800000000 && c.longitude <= 1800000000;
}

double greatCircleDistanceMetres(const GeoCoordinate& a,
                                 const GeoCoordinate& b) noexcept {
    const double lat1 = toRadians(a.latitude);
    const double lat2 = toRadians(b.latitude);
    const double dLat = lat2 - lat1;
    const double dLon = toRadians(b.longitude) - toRadians(a.longitude);
    const double sinLat = std::sin(dLat / 2.0);
    const double sinLon = std::sin(dLon / 2.0);
    const double h = sinLat * sinLat + std::cos(lat1) * std::cos(lat2) * sinLon * sinLon;
    const double clamped = std::min(1.0, std::max(0.0, h));
    return 2.0 * kEarthRadiusMetres * std::asin(std::sqrt(clamped));
}

GeographicRegion GeographicRegion::makeCircular(const GeoCoordinate& center,
                                                std::uint16_t radiusMetres) {
    GeographicRegion r;
    r.kind = Kind::Circular;
    r.circular = CircularRegion{center, radiusMetres};
    return r;
}

GeographicRegion GeographicRegion::makeRectangles(
    std::vector<RectangularRegion> rects) {
    GeographicRegion r;
    r.kind = Kind::Rectangular;
    r.rectangles = std::move(rects);
    return r;
}

GeographicRegion GeographicRegion::makeIdentified(
    std::vector<IdentifiedRegion> ids) {
    GeographicRegion r;
    r.kind = Kind::Identified;
    r.identified = std::move(ids);
    return r;
}

bool GeographicRegion::containsPoint(const GeoCoordinate& point) const noexcept {
    if (!specified() || !isValidGeoCoordinate(point)) {
        return false;
    }
    switch (kind) {
    case Kind::Circular:
        return circular.has_value() &&
               greatCircleDistanceMetres(circular->center, point) <=
                   static_cast<double>(circular->radius) + kEpsilonMetres;
    case Kind::Rectangular:
        return rectanglesContainPoint(rectangles, point);
    case Kind::Identified:
        // Without a geographic database an IdentifiedRegion cannot be used to
        // prove that a coordinate is inside it.
        return false;
    case Kind::Unspecified:
        return false;
    }
    return false;
}

ContainmentResult GeographicRegion::containsRegion(
    const GeographicRegion& child) const {
    if (!specified()) {
        return ContainmentResult::no("parent region is absent");
    }
    if (!child.specified()) {
        return ContainmentResult::no("child region is absent (unbounded)");
    }

    switch (kind) {
    case Kind::Circular: {
        if (!circular.has_value()) {
            return ContainmentResult::no("parent circular region is empty");
        }
        const double parentRadius =
            static_cast<double>(circular->radius) + kEpsilonMetres;

        if (child.kind == Kind::Circular) {
            if (!child.circular.has_value()) {
                return ContainmentResult::no("child circular region is empty");
            }
            const double distance = greatCircleDistanceMetres(
                circular->center, child.circular->center);
            if (distance + static_cast<double>(child.circular->radius) <=
                parentRadius) {
                return ContainmentResult::yes();
            }
            return ContainmentResult::no(
                "child circle extends beyond parent circle");
        }

        if (child.kind == Kind::Rectangular) {
            for (const auto& rect : child.rectangles) {
                const std::int32_t midLon = midpointLongitude(rect);
                const std::int32_t midLat = static_cast<std::int32_t>(
                    (static_cast<long long>(rect.northWest.latitude) +
                     rect.southEast.latitude) / 2);
                const GeoCoordinate samples[] = {
                    rect.northWest,
                    rect.southEast,
                    {rect.northWest.latitude, rect.southEast.longitude},
                    {rect.southEast.latitude, rect.northWest.longitude},
                    {midLat, midLon},
                    {rect.northWest.latitude, midLon},
                    {rect.southEast.latitude, midLon},
                    {midLat, rect.northWest.longitude},
                    {midLat, rect.southEast.longitude},
                };
                for (const auto& p : samples) {
                    if (!isValidGeoCoordinate(p) ||
                        greatCircleDistanceMetres(circular->center, p) >
                            parentRadius) {
                        return ContainmentResult::no(
                            "child rectangle extends beyond parent circle");
                    }
                }
            }
            return ContainmentResult::yes();
        }

        return ContainmentResult::no(
            "identified child cannot be spatially contained by a circle");
    }

    case Kind::Rectangular: {
        if (rectangles.empty()) {
            return ContainmentResult::no("parent rectangle list is empty");
        }

        if (child.kind == Kind::Rectangular) {
            for (const auto& r : child.rectangles) {
                const GeoCoordinate samples[] = {
                    r.northWest,
                    r.southEast,
                    {r.northWest.latitude, r.southEast.longitude},
                    {r.southEast.latitude, r.northWest.longitude},
                };
                bool contained = false;
                for (const auto& parentRect : rectangles) {
                    bool allInside = true;
                    for (const auto& p : samples) {
                        if (!isValidGeoCoordinate(p) ||
                            !rectangleContainsPoint(parentRect, p)) {
                            allInside = false;
                            break;
                        }
                    }
                    if (allInside) {
                        contained = true;
                        break;
                    }
                }
                if (!contained) {
                    return ContainmentResult::no(
                        "child rectangle is not contained in one parent rectangle");
                }
            }
            return ContainmentResult::yes();
        }

        if (child.kind == Kind::Circular) {
            if (!child.circular.has_value()) {
                return ContainmentResult::no("child circle is empty");
            }
            const double radius = static_cast<double>(child.circular->radius);
            if (radius <= kEpsilonMetres) {
                for (const auto& parentRect : rectangles) {
                    if (rectangleContainsPoint(parentRect,
                                               child.circular->center)) {
                        return ContainmentResult::yes();
                    }
                }
                return ContainmentResult::no(
                    "child circle centre is outside parent rectangle");
            }

            const double dLat = radius * kDegreesPerMetreLat;
            const double dLonDeg = radius / metresPerDegreeLongitude(
                                               child.circular->center.latitude);
            const long double lat = child.circular->center.latitude;
            const long double lon = child.circular->center.longitude;
            const long double dLatFixed = dLat * 1e7L;
            const long double dLonFixed = dLonDeg * 1e7L;

            const GeoCoordinate samples[] = {
                {clampLatitude(lat + dLatFixed), wrapLongitude(lon - dLonFixed)},
                {clampLatitude(lat + dLatFixed), wrapLongitude(lon + dLonFixed)},
                {clampLatitude(lat - dLatFixed), wrapLongitude(lon - dLonFixed)},
                {clampLatitude(lat - dLatFixed), wrapLongitude(lon + dLonFixed)},
                child.circular->center,
            };
            for (const auto& parentRect : rectangles) {
                bool allInside = true;
                for (const auto& p : samples) {
                    if (!isValidGeoCoordinate(p) ||
                        !rectangleContainsPoint(parentRect, p)) {
                        allInside = false;
                        break;
                    }
                }
                if (allInside) {
                    return ContainmentResult::yes();
                }
            }
            return ContainmentResult::no(
                "child circle bounding box is not contained in one parent rectangle");
        }

        return ContainmentResult::no(
            "identified child cannot be spatially contained by a rectangle");
    }

    case Kind::Identified: {
        if (child.kind != Kind::Identified) {
            return ContainmentResult::no(
                "spatial child cannot be contained by an identified region");
        }
        for (const auto& parent : identified) {
            for (const auto& c : child.identified) {
                bool contained = false;
                switch (parent.kind) {
                case IdentifiedRegion::Kind::CountryOnly:
                    contained = parent.country == c.country;
                    break;
                case IdentifiedRegion::Kind::CountryAndRegions:
                    contained = regionIsSubsetOfCountryAndRegions(parent, c);
                    break;
                case IdentifiedRegion::Kind::CountryAndSubregions:
                    contained = regionIsSubsetOfCountryAndSubregions(parent, c);
                    break;
                }
                if (contained) {
                    return ContainmentResult::yes();
                }
            }
        }
        return ContainmentResult::no(
            "identified child is not contained by parent identified region");
    }

    case Kind::Unspecified:
        break;
    }

    return ContainmentResult::no("unspecified region");
}

} // namespace cv2x
