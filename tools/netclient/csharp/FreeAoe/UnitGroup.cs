using FreeAoe.Protocol;

namespace FreeAoe;

/// <summary>A lobby slot: who joined, before (and during) the match.</summary>
public sealed record LobbyPlayer(int PlayerId, int Team, bool Connected, ClientKind Kind, string Name);

/// <summary>
/// Several units given one order together (one command to the server, like a box selection).
/// Build it with <c>units.ToGroup()</c>, e.g. <c>game.Me.Military.ToGroup().AttackAsync(enemy)</c>.
/// </summary>
public sealed class UnitGroup<T> : IReadOnlyList<T> where T : Unit
{
    private readonly List<T> m_units;

    public UnitGroup(IEnumerable<T> units) => m_units = [.. units.Distinct()];

    public int Count => m_units.Count;
    public T this[int index] => m_units[index];
    public IEnumerator<T> GetEnumerator() => m_units.GetEnumerator();
    System.Collections.IEnumerator System.Collections.IEnumerable.GetEnumerator() => GetEnumerator();

    /// <summary>The middle of the group.</summary>
    public Position Center => m_units.Count == 0 ? default
        : new Position(m_units.Average(u => u.Position.X), m_units.Average(u => u.Position.Y));

    public Task<CommandResult> MoveAsync(Position to) => Send(CommandType.Move, position: to);
    public Task<CommandResult> StopAsync() => Send(CommandType.Stop);
    public Task<CommandResult> AttackAsync(GameObject target) => Send(CommandType.ActOn, target);
    public Task<CommandResult> InteractAsync(GameObject target) => Send(CommandType.ActOn, target);
    public Task<CommandResult> GarrisonAsync(Building building) => Send(CommandType.Garrison, building);
    public Task<CommandResult> SetStanceAsync(Stance stance) => Send(CommandType.Stance, param: (byte)stance);
    /// <summary>Two or more military units re-form in it, in place or on the way.</summary>
    public Task<CommandResult> SetFormationAsync(Formation formation) => Send(CommandType.Formation, param: (byte)formation);
    public Task<CommandResult> DeleteAsync() => Send(CommandType.Delete);

    internal Task<CommandResult> Send(CommandType type, GameObject? target = null, Position? position = null, byte param = 0) =>
        m_units.Count == 0
            ? Task.FromResult(CommandResult.Refused(ResultCode.InvalidCommand, "the group is empty"))
            : m_units[0].Game.Command(type, m_units, target, position, param: param);

    public override string ToString() => $"{Count} units";
}

public static class GameObjectExtensions
{
    public static UnitGroup<T> ToGroup<T>(this IEnumerable<T> units) where T : Unit => new(units);

    public static T? ClosestTo<T>(this IEnumerable<T> objects, Position position) where T : GameObject =>
        objects.MinBy(o => o.DistanceTo(position));

    public static T? ClosestTo<T>(this IEnumerable<T> objects, GameObject other) where T : GameObject =>
        objects.Where(o => !ReferenceEquals(o, other)).MinBy(o => o.DistanceTo(other));

    public static IEnumerable<T> Within<T>(this IEnumerable<T> objects, Position center, float radius) where T : GameObject =>
        objects.Where(o => o.DistanceTo(center) <= radius);

    /// <summary>Only the objects of one type, e.g. <c>game.Me.Buildings.OfUnitType(UnitType.House)</c>.</summary>
    public static IEnumerable<T> OfUnitType<T>(this IEnumerable<T> objects, UnitType type) where T : GameObject =>
        objects.Where(o => o.Type == type);

    // Villager groups

    /// <summary>All of them build the same foundation.</summary>
    public static Task<BuildResult> BuildAsync(this UnitGroup<Villager> villagers, UnitType type, Position at, byte orientation = 0) =>
        villagers.Count == 0
            ? Task.FromResult(new BuildResult(ResultCode.InvalidCommand, "the group is empty", null))
            : villagers[0].Game.Build(villagers, type, at, orientation);

    public static Task<CommandResult> GatherAsync(this UnitGroup<Villager> villagers, GameObject source) =>
        villagers.Send(CommandType.ActOn, source);

    public static Task<CommandResult> HelpBuildAsync(this UnitGroup<Villager> villagers, Building foundation) =>
        villagers.Send(CommandType.ActOn, foundation);
}
