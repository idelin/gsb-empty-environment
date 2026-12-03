#ifndef CV2X_GEOGRAPHY_HPP
#define CV2X_GEOGRAPHY_HPP

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "cv2x/common.hpp"

namespace cv2x {

struct TwoDLocation {
    GeoCoordinate position;
};

struct ThreeDLocation {
    GeoCoordinate position;
    std::int32_t elevation = 0; // metres, 1609.2 Elevation range -4096..61439
};

struct CircularRegion {
    GeoCoordinate center;
    std::uint16_t radius = 0; // metres
};

struct RectangularRegion {
    GeoCoordinate northWest;
    GeoCoordinate southEast;
};

struct RegionAndSubregions {
    std::uint8_t region = 0;
    std::vector<std::uint16_t> subregions;
};

struct IdentifiedRegion {
    enum class Kind {
        CountryOnly,
        CountryAndRegions,
        CountryAndSubregions,
    };

    Kind kind = Kind::CountryOnly;
    std::uint16_t country = 0;
    std::vector<std::uint8_t> regions;
    std::vector<RegionAndSubregions> regionAndSubregions;
};

struct ContainmentResult {
    bool contained = false;
    std::string reason;

    static ContainmentResult yes() { return {true, {}}; }
    static ContainmentResult no(std::string why) { return {false, std::move(why)}; }
};

// A GeographicRegion is a CHOICE.  `Unspecified` is only used for a region
// field that was absent; callers must treat an absent child region as broader
// than a parent region and reject containment.
struct GeographicRegion {
    enum class Kind {
        Unspecified,
        Circular,
        Rectangular,
        Identified,
    };

    Kind kind = Kind::Unspecified;
    std::optional<CircularRegion> circular;
    std::vector<RectangularRegion> rectangles;
    std::vector<IdentifiedRegion> identified;

    bool specified() const noexcept { return kind != Kind::Unspecified; }

    // Point-in-region tests used for HeaderInfo.generationLocation.
    bool containsPoint(const GeoCoordinate& point) const noexcept;

    // Strict containment of `child` by this region.  IdentifiedRegion has no
    // coordinate geometry, so a spatial child can only be contained by an
    // identical/spatially-compatible identified region, never assumed.
    ContainmentResult containsRegion(const GeographicRegion& child) const;

    // Convenience helpers used by tests and callers.
    static GeographicRegion makeCircular(const GeoCoordinate& center,
                                         std::uint16_t radiusMetres);
    static GeographicRegion makeRectangles(
        std::vector<RectangularRegion> rectangles);
    static GeographicRegion makeIdentified(
        std::vector<IdentifiedRegion> identified);
};

double greatCircleDistanceMetres(const GeoCoordinate& a,
                                 const GeoCoordinate& b) noexcept;

} // namespace cv2x

#endif // CV2X_GEOGRAPHY_HPP
