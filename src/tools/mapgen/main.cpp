// Generates a map without starting the game and writes a top-down preview.
//
// usage: mapgen <arabia|arena> <output.ppm> [seed] [size]

#include <iostream>
#include <memory>
#include <string>

#include "debug/GeneratedMapGame.h"
#include "global/Config.h"
#include "mechanics/Map.h"

int main(int argc, char **argv)
{
    if (argc < 3) {
        std::cerr << "usage: " << argv[0] << " <arabia|arena> <output.ppm> [seed] [size] [team size]" << std::endl;
        return 1;
    }

    const std::string style = argv[1];
    if (style != "arabia" && style != "arena") {
        std::cerr << "unknown map style " << style << std::endl;
        return 1;
    }
    if (argc > 3) {
        Config::Inst().setValue(Config::MapSeed, argv[3]);
    }
    if (argc > 4 && std::string(argv[4]) != "0") {
        Config::Inst().setValue(Config::MapSize, argv[4]);
    }
    if (argc > 5) {
        Config::Inst().setValue(Config::TeamSize, argv[5]);
    }

    std::shared_ptr<Map> map = std::make_shared<Map>();
    GeneratedMapGame game(map, nullptr, style == "arabia" ? GeneratedMapGame::Style::Arabia : GeneratedMapGame::Style::Arena);
    game.setupMap();

    if (!game.writePreview(argv[2])) {
        return 1;
    }
    std::cout << "Wrote " << argv[2] << std::endl;
    return 0;
}
