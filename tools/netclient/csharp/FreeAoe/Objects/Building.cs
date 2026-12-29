using FreeAoe.Protocol;

namespace FreeAoe;

/// <summary>A building: trains units, researches, holds garrisons. Starts as a foundation.</summary>
public class Building : GameObject
{
    internal Building(Game game, UnitData data) : base(game, data)
    {
    }

    /// <summary>Construction, 0..1.</summary>
    public float Progress => Data.Progress;
    public bool IsFinished => Data.Progress >= 1f;
    public bool IsUnderConstruction => !IsFinished;

    // Production, your own buildings only
    public int QueueLength => Data.QueueLength;
    public bool IsProducing => Data.Producing != Wire.NoType;
    /// <summary>The unit being trained, null when idle or researching.</summary>
    public UnitType? Training => IsProducing && !Data.ProducingResearch ? new UnitType(Data.Producing) : null;
    /// <summary>The technology being researched, null when idle or training.</summary>
    public Technology? Researching => IsProducing && Data.ProducingResearch ? new Technology(Data.Producing) : null;
    /// <summary>Of the current unit or technology, 0..1.</summary>
    public float ProductionProgress => Data.ProductionProgress;

    /// <summary>Your units garrisoned in it.</summary>
    public IEnumerable<Unit> GarrisonedUnits => Game.Objects.OfType<Unit>().Where(u => u.Data.GarrisonedIn == Id);

    /// <summary>Queues <paramref name="count"/> units (1 to 20).</summary>
    public Task<CommandResult> TrainAsync(UnitType type, int count = 1)
    {
        if (count is < 1 or > Wire.MaxTrainCount) {
            throw new ArgumentOutOfRangeException(nameof(count), $"1 to {Wire.MaxTrainCount}");
        }
        return Game.Command(CommandType.Train, target: this, typeId: type.Id, count: (ushort)count);
    }

    public Task<CommandResult> ResearchAsync(Technology technology) =>
        Game.Command(CommandType.Research, target: this, typeId: technology.Id);

    /// <summary>Where the units it trains go.</summary>
    public Task<CommandResult> SetGatherPointAsync(Position at) => Game.Command(CommandType.Move, [this], position: at);

    /// <summary>Lets out the given units, or everyone.</summary>
    public Task<CommandResult> UngarrisonAsync(IEnumerable<Unit>? units = null) =>
        Game.Command(CommandType.Ungarrison, units, target: this);

    /// <summary>
    /// Waits until construction is done; false if it was destroyed or the time ran out.
    /// <paramref name="onProgress"/> gets the progress (0..1) whenever it changes.
    /// </summary>
    public async Task<bool> WaitUntilFinishedAsync(Action<float>? onProgress = null, TimeSpan? timeout = null)
    {
        float last = -1;
        await Game.WaitUntilAsync(() => {
            float progress = Progress;
            if (onProgress != null && progress != last) {
                last = progress;
                onProgress(progress);
            }
            return IsFinished || IsGone;
        }, timeout ?? TimeSpan.FromMinutes(10));
        return IsFinished && !IsGone;
    }
}

public sealed class TownCenter : Building
{
    internal TownCenter(Game game, UnitData data) : base(game, data)
    {
    }

    public Task<CommandResult> TrainVillagersAsync(int count = 1) => TrainAsync(UnitType.VillagerMale, count);

    public Task<CommandResult> ResearchLoomAsync() => ResearchAsync(Technology.Loom);

    /// <summary>Researches the next age.</summary>
    public Task<CommandResult> AdvanceAgeAsync() => ResearchAsync(Game.Me.Age switch {
        Age.Dark => Technology.FeudalAge,
        Age.Feudal => Technology.CastleAge,
        _ => Technology.ImperialAge,
    });
}

/// <summary>Something of Gaia's: trees, mines, bushes, wild animals.</summary>
public sealed class Resource : GameObject
{
    internal Resource(Game game, UnitData data) : base(game, data)
    {
    }

    /// <summary>What a villager gets from it (None for types this library doesn't know).</summary>
    public ResourceKind Kind => Type.ResourceKind;
    public bool IsAnimal => Type.IsAnimal;
}
