using FreeAoe.Protocol;

namespace FreeAoe;

/// <summary>Anything that walks: soldiers, scouts, villagers, monks, sheep you own.</summary>
public class Unit : GameObject
{
    internal Unit(Game game, UnitData data) : base(game, data)
    {
    }

    public Activity Activity => (Activity)Data.ActionType;
    public bool IsIdle => Data.ActionType == 0;
    public bool IsGarrisoned => Data.Has(UnitFlags.Garrisoned);
    /// <summary>The building it is garrisoned in, if your team sees it.</summary>
    public Building? GarrisonedIn => Data.GarrisonedIn == 0 ? null : Game.Find<Building>(Data.GarrisonedIn);

    /// <summary>What it carries (villagers on their way to drop off).</summary>
    public ResourceKind Carrying => Data.CarryType switch {
        0 => ResourceKind.Food,
        1 => ResourceKind.Wood,
        2 => ResourceKind.Stone,
        3 => ResourceKind.Gold,
        _ => ResourceKind.None,
    };
    public float CarryAmount => Data.CarryAmount;

    /// <summary>Your own units only, others report Aggressive.</summary>
    public Stance Stance => Data.Stance;
    public Formation Formation => Data.Formation;
    /// <summary>What it is working on or fighting, your own units only.</summary>
    public GameObject? Target => Data.TargetId == 0 ? null : Game.Find(Data.TargetId);

    public Task<CommandResult> MoveAsync(Position to) => Game.Command(CommandType.Move, [this], position: to);
    public Task<CommandResult> MoveAsync(float x, float y) => MoveAsync(new Position(x, y));

    /// <summary>Stops whatever it is doing.</summary>
    public Task<CommandResult> StopAsync() => Game.Command(CommandType.Stop, [this]);

    /// <summary>Attacks an enemy (or a wild animal) in sight.</summary>
    public Task<CommandResult> AttackAsync(GameObject target) => InteractAsync(target);

    /// <summary>
    /// A right click on <paramref name="target"/>: the server picks what to do with it
    /// (attack, gather, build, repair, garrison, convert).
    /// </summary>
    public Task<CommandResult> InteractAsync(GameObject target) => Game.Command(CommandType.ActOn, [this], target: target);

    public Task<CommandResult> GarrisonAsync(Building building) => Game.Command(CommandType.Garrison, [this], target: building);

    public Task<CommandResult> SetStanceAsync(Stance stance) => Game.Command(CommandType.Stance, [this], param: (byte)stance);

    /// <summary>Waits until it has nothing to do (or is gone); false on timeout.</summary>
    public Task<bool> WaitUntilIdleAsync(TimeSpan? timeout = null) => Game.WaitUntilAsync(() => IsIdle || IsGone, timeout);
}

/// <summary>A villager: builds, gathers and repairs, on top of what every unit does.</summary>
public sealed class Villager : Unit
{
    internal Villager(Game game, UnitData data) : base(game, data)
    {
    }

    public bool IsCarrying => Carrying != ResourceKind.None && CarryAmount > 0;
    public bool IsBuilding => Activity == Activity.Building;
    public bool IsGathering => Activity is Activity.Gathering or Activity.DroppingOff;

    /// <summary>
    /// Places a foundation of <paramref name="type"/> at <paramref name="at"/>, pays for it and starts building.
    /// The server refuses blocked or unexplored spots, so try another spot on <see cref="ResultCode.InvalidPosition"/>
    /// (<see cref="Map.SpotsAround"/> gives candidates). On success the result has the new building.
    /// </summary>
    public Task<BuildResult> BuildAsync(UnitType type, Position at, byte orientation = 0) => Game.Build([this], type, at, orientation);

    /// <summary>Works on a foundation of yours.</summary>
    public Task<CommandResult> HelpBuildAsync(Building foundation) => InteractAsync(foundation);

    /// <summary>Repairs a damaged building of yours.</summary>
    public Task<CommandResult> RepairAsync(Building building) => InteractAsync(building);

    /// <summary>Gathers from a tree, mine, bush, wild animal in sight, or your own livestock.</summary>
    public Task<CommandResult> GatherAsync(GameObject source) => InteractAsync(source);
}

/// <summary>A monk: converts enemy units to you.</summary>
public sealed class Monk : Unit
{
    internal Monk(Game game, UnitData data) : base(game, data)
    {
    }

    public bool IsConverting => Activity == Activity.Converting;

    /// <summary>
    /// Starts converting an enemy (or gaia) unit within 9 tiles: it may convert from 4 s on and surely at 10 s,
    /// then the unit is yours and the monk rests for 60 s. Buildings and monks can't be converted.
    /// </summary>
    public Task<CommandResult> ConvertAsync(Unit target) => InteractAsync(target);
}
