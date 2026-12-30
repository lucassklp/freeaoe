namespace FreeAoe;

/// <summary>The server's answer to a command. doc/net-api.md, table 12.2.</summary>
public enum ResultCode : byte
{
    Ok = 0,
    /// <summary>A unit or building in the command is not yours (allied ones included), or is dead.</summary>
    NotOwner = 1,
    /// <summary>The target is not in sight of your team.</summary>
    TargetNotVisible = 2,
    /// <summary>Attacking or converting an ally.</summary>
    FriendlyTarget = 3,
    CantAfford = 4,
    /// <summary>Outside the map, ground the team doesn't see right now, or a blocked spot.</summary>
    InvalidPosition = 5,
    /// <summary>A type these units can't build, this building can't train, or that is not a building.</summary>
    InvalidType = 6,
    /// <summary>The units have nothing to do with that target.</summary>
    NoTask = 7,
    /// <summary>The match did not start, or you are out of it.</summary>
    NotRunning = 8,
    InvalidCommand = 9,
    /// <summary>The building is not finished, or the research is not available.</summary>
    NotAvailable = 10,
    /// <summary>A building or a monk, or the monk is resting after a conversion.</summary>
    CantConvert = 11,
}

public static class ResultCodeExtensions
{
    /// <summary>The name the server uses in the match log (snake_case).</summary>
    public static string Name(this ResultCode code) => code switch {
        ResultCode.Ok => "ok",
        ResultCode.NotOwner => "not_owner",
        ResultCode.TargetNotVisible => "target_not_visible",
        ResultCode.FriendlyTarget => "friendly_target",
        ResultCode.CantAfford => "cant_afford",
        ResultCode.InvalidPosition => "invalid_position",
        ResultCode.InvalidType => "invalid_type",
        ResultCode.NoTask => "no_task",
        ResultCode.NotRunning => "not_running",
        ResultCode.InvalidCommand => "invalid_command",
        ResultCode.NotAvailable => "not_available",
        ResultCode.CantConvert => "cant_convert",
        _ => "unknown",
    };
}

/// <summary>Why the server refused to let us join.</summary>
public enum RejectReason : byte
{
    Full = 1,
    TeamFull = 2,
    BadVersion = 3,
    GameStarted = 4,
    InvalidTeam = 5,
    ObserversDisabled = 6,
    InvalidPlayer = 7,
}

/// <summary>What kind of client a lobby entry is.</summary>
public enum ClientKind : byte
{
    Gui = 0,
    Api = 1,
    Observer = 2,
}

public enum Stance : byte
{
    Aggressive = 0,
    Defensive = 1,
    StandGround = 2,
    NoAttack = 3,
}

/// <summary>How a group of military units marches. Line is the default.</summary>
public enum Formation : byte
{
    Line = 0,
    Box = 1,
    Staggered = 2,
    Flank = 3,
}

public enum TileVisibility : byte
{
    /// <summary>Your team never saw it.</summary>
    Unexplored = 0,
    /// <summary>Seen before, under the fog now.</summary>
    Explored = 1,
    /// <summary>In sight right now.</summary>
    Visible = 2,
}

/// <summary>What a unit is doing.</summary>
public enum Activity : byte
{
    Idle = 0,
    Moving = 1,
    Placing = 2,
    Building = 3,
    Gathering = 4,
    DroppingOff = 5,
    Attacking = 6,
    Flying = 7,
    Garrisoning = 8,
    Converting = 9,
}

public enum ResourceKind
{
    None,
    Food,
    Wood,
    Gold,
    Stone,
}

public enum Age : byte
{
    Dark = 0,
    Feudal = 1,
    Castle = 2,
    Imperial = 3,
}
