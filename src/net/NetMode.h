#pragma once

#include "core/Types.h"

#include <memory>
#include <string>

class Engine;
class GameState;
struct Player;
struct VisibilityMap;

/// What the Engine needs to know when the game runs over the network, either
/// as the server (simulates, the window is a spectator) or as a client (shows
/// what the server sends, orders go to the server).
class INetMode
{
public:
    virtual ~INetMode() = default;

    /// Before GameState::init(), to change how the game is set up
    virtual void prepare(GameState &state) = 0;

    /// After GameState::init()
    virtual void attach(const std::shared_ptr<GameState> &state, Engine *engine) = 0;

    /// Network traffic, every frame; true if the screen needs a redraw
    virtual bool update(const Time now) = 0;

    /// Whether GameState::update() should run (the server waits for everyone to join)
    virtual bool runSimulation() const = 0;

    /// Whether mouse and keyboard can give orders (not on the server spectator)
    virtual bool allowsOrders() const = 0;

    /// A key press, before the normal handling; true if it was used
    virtual bool handleKey(const int /*sfKeyCode*/) { return false; }

    /// The visibility to draw, or nullptr for the human player's own
    virtual std::shared_ptr<VisibilityMap> displayVisibility() const { return nullptr; }

    /// Shown in the middle of the screen when the match is over, empty while it runs
    virtual std::string resultText() const = 0;

    /// One line at the top of the screen (lobby, whose view is shown, connection problems)
    virtual std::string statusText() const { return {}; }

    /// Title of the window, empty for the default
    virtual std::string windowTitle() const { return {}; }
};
