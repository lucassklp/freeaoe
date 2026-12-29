// Basic controls with the FreeAoe object model, step by step (the same steps
// as tools/netclient/python/basic_controls.py):
//
//   1. join the match and wait for it to start
//   2. select a villager: take the Villager object closest to the town center
//   3. move it
//   4. build a house next to the town center, trying spots until the server accepts one
//   5. send a second villager to help build it
//   6. train a villager at the town center
//   7. wait until the house is done, printing what happens
//
// Run a server first, for example:
//     ./build/freeaoe --server --game-sample=arabia --team-size=1
// then:
//     dotnet run --project tools/netclient/csharp/BasicControls -- --name Bob --team 1
//
// With --stay the bot keeps its player in the match after the steps (leaving
// counts as resigning), until Ctrl+C.

using FreeAoe;

string host = "127.0.0.1";
int port = Game.DefaultPort;
string name = "CSharp";
int team = 0;
bool stay = false;
for (int i = 0; i < args.Length; i++) {
    switch (args[i]) {
    case "--host": host = args[++i]; break;
    case "--port": port = int.Parse(args[++i]); break;
    case "--name": name = args[++i]; break;
    case "--team": team = int.Parse(args[++i]); break;
    case "--stay": stay = true; break;
    default:
        Console.Error.WriteLine("usage: BasicControls [--host H] [--port P] [--name N] [--team 1|2] [--stay]");
        return 2;
    }
}

static void Say(string text) => Console.WriteLine($"{DateTime.Now:HH:mm:ss} {text}");

// 1. Join: the server gives us a player slot, then everyone waits in the lobby
Game game;
try {
    game = await Game.JoinAsync(host, port, name, team);
} catch (RejectedException e) {
    Say($"the server refused us: {e.Message}");
    return 1;
}
await using Game _ = game;

game.Converted += c => Say($"  {c.Text}: {c.Type} #{c.UnitId}, {c.From.Name} -> {c.To.Name}");
game.PlayerDefeated += p => Say($"  {p} was defeated");
game.PlayerConnectionChanged += (p, connected) => Say($"  {p} {(connected ? "is back" : "lost the connection")}");

var quit = new CancellationTokenSource();
Console.CancelKeyPress += (_, e) => { e.Cancel = true; quit.Cancel(); };

Me me = game.Me;
Say($"joined as {me}, waiting for the others...");
await game.WaitStartAsync();
Say($"match started on a {game.Map.Columns}x{game.Map.Rows} map: {string.Join(", ", game.Players)}");

// 2. Select a villager: our units are objects, pick the one we want
TownCenter? townCenter = me.TownCenter;
Villager? villager = townCenter == null ? null : me.Villagers.ClosestTo(townCenter);
if (townCenter == null || villager == null) {
    Say("no villager or town center?");
    return 1;
}
Say($"selected {villager}, {townCenter}");

// 3. Move it two tiles towards the side of the town center away from the middle
float dx = townCenter.Position.X < game.Map.Center.X ? -2 : 2;
Say($"move: {await villager.MoveAsync(villager.Position.Offset(dx, 0))}");
await Task.Delay(1500);

// 4. Build a house. Placing can fail (blocked, not in sight, too little wood):
//    the result says why, so try the next spot.
Say($"we have {me.Resources}, population {me.Population}/{me.PopulationCap}");
Building? house = null;
foreach (Position spot in game.Map.SpotsAround(townCenter.Position, minRadius: 5, maxRadius: 8, awayFrom: game.Map.Center).Take(20)) {
    BuildResult result = await villager.BuildAsync(UnitType.House, spot);
    Say($"build house at {spot}: {result}");
    if (result.Ok) {
        house = result.Foundation;
        break;
    }
    if (result.Code == ResultCode.CantAfford) {
        break;
    }
}
if (house == null) {
    Say("could not place a house");
    return 1;
}
Say($"the foundation is {house}");

// 5. A second villager helps build it
Villager? helper = me.Villagers.Where(v => v != villager).ClosestTo(house);
if (helper != null) {
    Say($"{helper} helps build: {await helper.HelpBuildAsync(house)}");
}

// 6. Train a villager at the town center
Say($"train villager: {await townCenter.TrainVillagersAsync()}");

// 7. Wait for the house; the object updates itself, with its construction progress
int shown = -1;
bool built = await house.WaitUntilFinishedAsync(progress => {
    int percent = (int)(progress * 100);
    if (percent / 20 != shown / 20) {
        shown = percent;
        Say($"house {percent}% built");
    }
}, TimeSpan.FromMinutes(3));
Say(built ? $"house done, population cap is now {me.PopulationCap}" : "the house is gone");

if (townCenter.Training is { } training) {
    Say($"town center is training a {training}, {townCenter.ProductionProgress:P0} done");
}

if (stay) {
    Say("staying in the match, Ctrl+C to leave (that resigns)");
    while (!game.IsOver && !quit.IsCancellationRequested) {
        try {
            await Task.Delay(TimeSpan.FromSeconds(10), quit.Token);
        } catch (TaskCanceledException) {
            break;
        }
        Say($"{me.Resources}, population {me.Population}/{me.PopulationCap}, " +
            $"{me.Villagers.Count()} villagers, {me.Buildings.Count()} buildings, {game.VisibleEnemies.Count()} enemies in sight");
    }
    if (game.Won is { } won) {
        Say(won ? "we won" : $"game over, team {game.WinningTeam} won");
    }
}
return 0;
