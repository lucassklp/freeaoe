using FreeAoe.Protocol;

namespace FreeAoe;

/// <summary>
/// Anything on the map: a unit, a building or a resource. The same object lives for the whole
/// match and updates itself ten times a second, so you can keep it: <c>villager.Position</c> is
/// always the latest. When it dies, or is destroyed, <see cref="IsGone"/> turns true.
///
/// An enemy or gaia object that goes under the fog stays known with its last state
/// (<see cref="IsVisible"/> false) until your team sees the spot again without it.
///
/// Actions return the server's answer. Any object may be given orders, the server decides:
/// someone else's units answer <see cref="ResultCode.NotOwner"/>.
/// </summary>
public abstract class GameObject
{
    private volatile UnitData m_data;
    private volatile bool m_visible = true;
    private volatile bool m_gone;

    private protected GameObject(Game game, UnitData data)
    {
        Game = game;
        m_data = data;
    }

    public Game Game { get; }
    internal UnitData Data => m_data;

    public uint Id => m_data.Id;
    public UnitType Type => new(m_data.TypeId);
    public Player Owner => Game.PlayerById(m_data.Owner);

    public Position Position => new(m_data.X, m_data.Y);
    public float Elevation => m_data.Z;
    /// <summary>Facing, in radians.</summary>
    public float Angle => m_data.Angle;

    public float Hp => m_data.Hp;
    public float MaxHp => m_data.MaxHp;
    /// <summary>Hp / MaxHp, 0..1.</summary>
    public float Health => m_data.MaxHp > 0 ? m_data.Hp / m_data.MaxHp : 0;

    public bool IsMine => m_data.Has(UnitFlags.Own);
    public bool IsAlly => m_data.Has(UnitFlags.Ally);
    public bool IsEnemy => m_data.Has(UnitFlags.Enemy);
    public bool IsGaia => m_data.Has(UnitFlags.Gaia);
    public bool IsDying => m_data.Has(UnitFlags.Dying);

    /// <summary>In sight of your team in the latest update.</summary>
    public bool IsVisible => m_visible && !m_gone;
    /// <summary>Died, was destroyed or used up, or changed into something else: gone for good.</summary>
    public bool IsGone => m_gone;

    public float DistanceTo(Position position) => Position.DistanceTo(position);
    public float DistanceTo(GameObject other) => Position.DistanceTo(other.Position);

    /// <summary>Kills your own unit or destroys your own building.</summary>
    public Task<CommandResult> DeleteAsync() => Game.Command(CommandType.Delete, [this]);

    public override string ToString() => $"{Type} #{Id} of {Owner.Name} at {Position}";

    internal void Update(UnitData data)
    {
        m_data = data;
        m_visible = true;
    }

    internal void MarkHidden() => m_visible = false;
    internal void MarkGone() => m_gone = true;

    /// <summary>The class an object of this data belongs to; an object whose class changes is replaced.</summary>
    internal static Type ClassFor(UnitData data)
    {
        var type = new UnitType(data.TypeId);
        if (data.Has(UnitFlags.Building)) {
            return type.IsTownCenter ? typeof(TownCenter) : typeof(Building);
        }
        if (data.Has(UnitFlags.Gaia)) {
            return typeof(Resource);
        }
        if (type.IsVillager) {
            return typeof(Villager);
        }
        return type.IsMonk ? typeof(Monk) : typeof(Unit);
    }

    internal static GameObject Create(Game game, UnitData data)
    {
        Type kind = ClassFor(data);
        if (kind == typeof(TownCenter)) {
            return new TownCenter(game, data);
        }
        if (kind == typeof(Building)) {
            return new Building(game, data);
        }
        if (kind == typeof(Resource)) {
            return new Resource(game, data);
        }
        if (kind == typeof(Villager)) {
            return new Villager(game, data);
        }
        return kind == typeof(Monk) ? new Monk(game, data) : new Unit(game, data);
    }
}
