using System.Collections.Concurrent;
using FreeAoe.Protocol;

namespace FreeAoe;

/// <summary>One tile as your team knows it. Terrain is null until your team explores the tile.</summary>
public readonly record struct Tile(int X, int Y, TileVisibility Visibility, byte? Terrain, sbyte Elevation)
{
    public Position Center => new(X + 0.5f, Y + 0.5f);
}

/// <summary>The map, as far as your team has seen it: what is visible, explored and the terrain explored so far.</summary>
public sealed class Map
{
    private volatile byte[] m_visibility;
    private readonly ConcurrentDictionary<(int X, int Y), (byte Terrain, sbyte Elevation)> m_terrain = new();

    internal Map(int columns, int rows)
    {
        Columns = columns;
        Rows = rows;
        m_visibility = new byte[columns * rows];
    }

    public int Columns { get; }
    public int Rows { get; }
    public Position Center => new(Columns / 2f, Rows / 2f);

    public bool Contains(int x, int y) => x >= 0 && y >= 0 && x < Columns && y < Rows;
    public bool Contains(Position p) => p.X >= 0 && p.Y >= 0 && p.X < Columns && p.Y < Rows;

    public TileVisibility VisibilityAt(int x, int y)
    {
        byte[] visibility = m_visibility;
        return Contains(x, y) && y * Columns + x < visibility.Length ? (TileVisibility)visibility[y * Columns + x] : TileVisibility.Unexplored;
    }

    public TileVisibility VisibilityAt(Position p) => VisibilityAt(p.Tile.X, p.Tile.Y);
    public bool IsVisible(Position p) => VisibilityAt(p) == TileVisibility.Visible;
    public bool IsExplored(Position p) => VisibilityAt(p) != TileVisibility.Unexplored;

    public Tile TileAt(int x, int y)
    {
        bool known = m_terrain.TryGetValue((x, y), out (byte Terrain, sbyte Elevation) terrain);
        return new Tile(x, y, VisibilityAt(x, y), known ? terrain.Terrain : null, known ? terrain.Elevation : (sbyte)0);
    }

    /// <summary>How much of the map your team explored, 0..1.</summary>
    public float ExploredFraction
    {
        get {
            byte[] visibility = m_visibility;
            return visibility.Length == 0 ? 0 : visibility.Count(v => v != 0) / (float)visibility.Length;
        }
    }

    /// <summary>
    /// Spots the team sees right now around <paramref name="center"/>, ring by ring from <paramref name="minRadius"/>
    /// to <paramref name="maxRadius"/> tiles, 12 per ring. With <paramref name="awayFrom"/>, each ring
    /// starts on the side facing away from that point (e.g. the map center, to build behind your base).
    /// Good candidates to try a build order on: the server says which spots are free.
    /// </summary>
    public IEnumerable<Position> SpotsAround(Position center, int minRadius = 3, int maxRadius = 8, Position? awayFrom = null)
    {
        double start = awayFrom is { } away ? Math.Atan2(center.Y - away.Y, center.X - away.X) : 0;
        var seen = new HashSet<(int, int)>();
        for (int radius = minRadius; radius <= maxRadius; radius++) {
            for (int step = 0; step < 12; step++) {
                // Start pointing away, then alternate to either side
                double offset = ((step + 1) / 2) * (Math.PI / 6) * (step % 2 == 1 ? 1 : -1);
                int x = (int)Math.Round(center.X + radius * Math.Cos(start + offset), MidpointRounding.ToEven);
                int y = (int)Math.Round(center.Y + radius * Math.Sin(start + offset), MidpointRounding.ToEven);
                if (x < 1 || y < 1 || x >= Columns - 2 || y >= Rows - 2 || !seen.Add((x, y))) {
                    continue;
                }
                // The server only accepts BUILD on ground the team sees right now
                if (VisibilityAt(x, y) == TileVisibility.Visible) {
                    yield return new Position(x, y);
                }
            }
        }
    }

    internal void SetVisibility(byte[] visibility) => m_visibility = visibility;

    internal void AddTerrain(IEnumerable<TerrainTile> tiles)
    {
        foreach (TerrainTile tile in tiles) {
            m_terrain[(tile.X, tile.Y)] = (tile.Terrain, tile.Elevation);
        }
    }
}
