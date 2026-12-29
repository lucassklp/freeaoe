using System.Globalization;
using FreeAoe.Protocol;

namespace FreeAoe;

/// <summary>A player in the match (or Gaia, id 0). You only see what your team sees of other players.</summary>
public class Player
{
    internal Player(Game game, int id, int team, string name)
    {
        Game = game;
        Id = id;
        Team = team;
        Name = name;
    }

    public Game Game { get; }
    public int Id { get; }
    public int Team { get; internal set; }
    public string Name { get; internal set; }
    public int Color { get; internal set; }
    public int CivilizationId { get; internal set; }
    public bool IsAlive { get; internal set; } = true;
    public bool IsConnected { get; internal set; } = true;

    public bool IsGaia => Id == 0;
    /// <summary>You (or, for an observer, the player you watch).</summary>
    public bool IsMe => Game.Me is { } me && me.Id == Id;
    public bool IsAlly => !IsGaia && !IsMe && Game.Me is { } me && Team == me.Team;
    public bool IsEnemy => !IsGaia && Game.Me is { } me && Team != me.Team;

    /// <summary>This player's objects your team sees right now.</summary>
    public IEnumerable<GameObject> Objects => Game.Objects.Where(o => o.Data.Owner == Id);
    public IEnumerable<Unit> Units => Objects.OfType<Unit>();
    public IEnumerable<Building> Buildings => Objects.OfType<Building>();

    public override string ToString() => IsGaia ? "Gaia" : $"{Name} (player {Id}, team {Team})";
}

/// <summary>What you have in stock.</summary>
public readonly record struct Stockpile(float Food, float Wood, float Gold, float Stone)
{
    public override string ToString() =>
        string.Create(CultureInfo.InvariantCulture, $"food {Food:0}, wood {Wood:0}, gold {Gold:0}, stone {Stone:0}");
}

/// <summary>Your own player: resources, population, age, and your units and buildings by kind.</summary>
public sealed class Me : Player
{
    private volatile StateBox m_state = new(default, 0, 0, Age.Dark, new HashSet<Technology>());

    private sealed record StateBox(Stockpile Stock, int PopUsed, int PopCap, Age Age, IReadOnlySet<Technology> Researched);

    internal Me(Game game, int id, int team, string name) : base(game, id, team, name)
    {
    }

    public Stockpile Resources => m_state.Stock;
    public float Food => m_state.Stock.Food;
    public float Wood => m_state.Stock.Wood;
    public float Gold => m_state.Stock.Gold;
    public float Stone => m_state.Stock.Stone;

    public int Population => m_state.PopUsed;
    public int PopulationCap => m_state.PopCap;
    /// <summary>How many more units fit before you need another house.</summary>
    public int FreePopulation => Math.Max(0, m_state.PopCap - m_state.PopUsed);

    public Age Age => m_state.Age;
    public IReadOnlySet<Technology> Researched => m_state.Researched;
    public bool HasResearched(Technology technology) => m_state.Researched.Contains(technology);

    public IEnumerable<Villager> Villagers => Units.OfType<Villager>();
    public IEnumerable<Villager> IdleVillagers => Villagers.Where(v => v.IsIdle && !v.IsGarrisoned);
    public IEnumerable<Monk> Monks => Units.OfType<Monk>();
    /// <summary>Every unit that is not a villager, a monk or livestock.</summary>
    public IEnumerable<Unit> Military => Units.Where(u => u is not Villager and not Monk && !u.Type.IsAnimal);
    /// <summary>Your sheep and turkeys: villagers gather food from them (<see cref="Villager.GatherAsync"/>).</summary>
    public IEnumerable<Unit> Livestock => Units.Where(u => u.Type.IsAnimal);
    public IEnumerable<TownCenter> TownCenters => Buildings.OfType<TownCenter>();
    /// <summary>Your first town center, null when you have none.</summary>
    public TownCenter? TownCenter => TownCenters.FirstOrDefault();
    public IEnumerable<Building> Houses => Buildings.Where(b => b.Type == UnitType.House);

    public Task<CommandResult> ResignAsync() => Game.ResignAsync();

    internal void Apply(SnapshotData s) =>
        m_state = new StateBox(new Stockpile(s.Food, s.Wood, s.Gold, s.Stone), (int)MathF.Round(s.PopUsed), (int)MathF.Round(s.PopCap),
                               (Age)s.Age, s.Techs.Select(t => new Technology(t)).ToHashSet());
}
