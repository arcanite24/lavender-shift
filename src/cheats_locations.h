#pragma once

#include <array>
#include <string_view>

#include "cheats_destination.h"

namespace lavender_shift::cheats {

struct NamedDestination {
  std::string_view label;
  Destination point;
};

// Verified retail Southern Europe hub & festival coordinates extracted directly
// from media/tracks/Anthem/Ribbon_00/GameObjs.xml (*_destination_hub,
// festival_garage, festival_autoshow) and gamedb.slt RoadTripLocations.
inline constexpr std::array<NamedDestination, 9> kSouthernEuropeLandmarks = {{
    {"HORIZON FESTIVAL HUB", {6169.00f, 118.00f, -5935.00f}},
    {"FESTIVAL GARAGE", {6148.70f, 118.10f, -5848.30f}},
    {"FESTIVAL AUTOSHOW", {6176.00f, 120.00f, -6024.00f}},
    {"CASTELLETTO", {9544.49f, 3.81f, -7944.31f}},
    {"MONTELLINO", {8887.91f, 156.20f, -2859.76f}},
    {"SAN GIOVANNI", {5221.81f, 181.50f, -3422.98f}},
    {"SAINT-MARTIN", {1965.00f, 146.00f, -3075.00f}},
    {"NICE MASSENA", {-344.87f, 6.50f, -5813.21f}},
    {"SISTERON", {-4254.51f, 67.83f, -1727.37f}},
}};

// All 10 retail FH2 Southern Europe Barn Find locations extracted directly
// from media/gamemodes.zip (Anthem/barnfinds.xml),
// media/tracks/Anthem/Ribbon_00/GameObjs.xml (BARN_FIND_*_CLOSED), and
// media/db/gamedb.slt (BarnfindCars -> Data_Car).
inline constexpr std::array<NamedDestination, 10> kBarnFindLocations = {{
    {"BARN 1: 1967 LAMBORGHINI MIURA P400", {5668.34f, 177.48f, -6688.98f}},
    {"BARN 2: 1962 FERRARI 250 GT BERLINETTA LUSSO", {8949.67f, 109.01f, -5927.35f}},
    {"BARN 3: 1963 VOLKSWAGEN TYPE 2 DE LUXE", {9128.91f, 83.77f, -2276.88f}},
    {"BARN 4: 1984 FERRARI GTO", {6349.81f, 83.42f, -4116.41f}},
    {"BARN 5: 1954 JAGUAR XK120 SE", {4986.73f, 153.95f, -2266.18f}},
    {"BARN 6: 1945 JEEP WILLYS MB", {-271.31f, 73.29f, -2637.67f}},
    {"BARN 7: 1965 ALFA ROMEO GIULIA TZ2", {543.57f, 106.07f, -3229.11f}},
    {"BARN 8: 1961 MASERATI TIPO 61 BIRDCAGE", {-2693.40f, 144.30f, -5598.81f}},
    {"BARN 9: 1973 RENAULT ALPINE A110 1600S", {-1987.24f, 55.62f, -2221.64f}},
    {"BARN 10: 1974 FORD CAPRI RS3100", {10697.55f, 194.63f, -3739.25f}},
}};

}  // namespace lavender_shift::cheats
