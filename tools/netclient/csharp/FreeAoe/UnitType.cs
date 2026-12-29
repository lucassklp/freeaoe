namespace FreeAoe;

/// <summary>
/// A unit or building type, by its id in the game data (Age of Kings / The Conquerors).
/// The well-known ones have a name; any other id works too, e.g. <c>new UnitType(4)</c> for an archer.
/// </summary>
public readonly record struct UnitType(ushort Id)
{
    // Units
    public static readonly UnitType VillagerMale = new(83);
    public static readonly UnitType VillagerFemale = new(293);
    public static readonly UnitType Monk = new(125);
    public static readonly UnitType Militia = new(74);
    public static readonly UnitType EagleScout = new(751);
    public static readonly UnitType ScoutCavalry = new(448);

    // Buildings
    public static readonly UnitType TownCenter = new(109);
    public static readonly UnitType House = new(70);
    public static readonly UnitType Barracks = new(12);
    public static readonly UnitType Mill = new(68);
    public static readonly UnitType LumberCamp = new(562);
    public static readonly UnitType MiningCamp = new(584);
    public static readonly UnitType Farm = new(50);
    public static readonly UnitType Dock = new(45);

    // Gaia
    public static readonly UnitType GoldMine = new(66);
    public static readonly UnitType StoneMine = new(102);
    public static readonly UnitType ForageBush = new(59);
    public static readonly UnitType Sheep = new(594);
    public static readonly UnitType Turkey = new(833);
    public static readonly UnitType Deer = new(65);
    public static readonly UnitType Boar = new(48);
    public static readonly UnitType OakTree = new(349);
    public static readonly UnitType ForestTree = new(411);

    private static readonly Dictionary<ushort, string> s_names = new() {
        [83] = "villager", [293] = "villager", [125] = "monk", [286] = "monk", [74] = "militia",
        [751] = "eagle scout", [448] = "scout cavalry",
        [109] = "town center", [71] = "town center", [141] = "town center", [142] = "town center",
        [70] = "house", [12] = "barracks", [68] = "mill", [562] = "lumber camp", [584] = "mining camp",
        [50] = "farm", [45] = "dock",
        [66] = "gold mine", [102] = "stone mine", [59] = "forage bush", [594] = "sheep", [833] = "turkey",
        [65] = "deer", [48] = "boar", [349] = "oak tree", [411] = "tree", [350] = "palm tree", [351] = "pine tree",
        [413] = "snow pine tree", [414] = "jungle tree",
        // A villager's type changes with its task
        [56] = "fisherman", [57] = "fisherwoman", [118] = "builder", [120] = "forager", [122] = "hunter",
        [123] = "lumberjack", [124] = "stone miner", [156] = "repairer", [212] = "builder", [214] = "farmer",
        [216] = "hunter", [218] = "lumberjack", [220] = "stone miner", [222] = "repairer", [259] = "farmer",
        [354] = "forager", [579] = "gold miner", [581] = "gold miner", [590] = "shepherd", [592] = "shepherd",
    };

    private static readonly HashSet<ushort> s_villagers = [
        83, 293, 56, 57, 118, 120, 122, 123, 124, 156, 212, 214, 216, 218, 220, 222, 259, 354, 579, 581, 590, 592,
    ];
    private static readonly HashSet<ushort> s_townCenters = [109, 71, 141, 142];
    private static readonly HashSet<ushort> s_monks = [125, 286];
    private static readonly HashSet<ushort> s_animals = [594, 833, 65, 48];
    private static readonly HashSet<ushort> s_food = [59, 594, 833, 65, 48];
    private static readonly HashSet<ushort> s_wood = [349, 350, 351, 411, 413, 414];

    /// <summary>The name for well-known types, otherwise "type N".</summary>
    public string Name => s_names.TryGetValue(Id, out string? name) ? name : $"type {Id}";

    /// <summary>A villager changes type with its task (builder, lumberjack, farmer...): this covers all of them.</summary>
    public bool IsVillager => s_villagers.Contains(Id);
    /// <summary>The town center changes type with the age.</summary>
    public bool IsTownCenter => s_townCenters.Contains(Id);
    public bool IsMonk => s_monks.Contains(Id);
    public bool IsAnimal => s_animals.Contains(Id);

    /// <summary>What villagers get from it, for the well-known gaia types; None otherwise.</summary>
    public ResourceKind ResourceKind =>
        Id == GoldMine.Id ? ResourceKind.Gold :
        Id == StoneMine.Id ? ResourceKind.Stone :
        s_food.Contains(Id) ? ResourceKind.Food :
        s_wood.Contains(Id) ? ResourceKind.Wood : ResourceKind.None;

    public override string ToString() => Name;
}

/// <summary>A technology (research), by its id in the game data. Any id works, the well-known ones are named.</summary>
public readonly record struct Technology(ushort Id)
{
    public static readonly Technology Loom = new(22);
    public static readonly Technology FeudalAge = new(101);
    public static readonly Technology CastleAge = new(102);
    public static readonly Technology ImperialAge = new(103);
    public static readonly Technology Wheelbarrow = new(213);
    public static readonly Technology HandCart = new(249);

    private static readonly Dictionary<ushort, string> s_names = new() {
        [22] = "loom", [101] = "feudal age", [102] = "castle age", [103] = "imperial age",
        [213] = "wheelbarrow", [249] = "hand cart",
    };

    public string Name => s_names.TryGetValue(Id, out string? name) ? name : $"technology {Id}";

    public override string ToString() => Name;
}
