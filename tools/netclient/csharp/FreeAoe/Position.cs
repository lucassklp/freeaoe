using System.Globalization;

namespace FreeAoe;

/// <summary>A point on the map, in tiles: tile (x, y) spans x..x+1, its center is (x + 0.5, y + 0.5).</summary>
public readonly record struct Position(float X, float Y)
{
    public float DistanceTo(Position other)
    {
        float dx = X - other.X, dy = Y - other.Y;
        return MathF.Sqrt(dx * dx + dy * dy);
    }

    public Position Offset(float dx, float dy) => new(X + dx, Y + dy);

    /// <summary>The point <paramref name="distance"/> tiles from here towards <paramref name="target"/>.</summary>
    public Position Toward(Position target, float distance)
    {
        float length = DistanceTo(target);
        if (length < 1e-4f) {
            return this;
        }
        return new Position(X + (target.X - X) / length * distance, Y + (target.Y - Y) / length * distance);
    }

    /// <summary>The tile this point is on.</summary>
    public (int X, int Y) Tile => ((int)MathF.Floor(X), (int)MathF.Floor(Y));

    public static Position operator +(Position a, Position b) => new(a.X + b.X, a.Y + b.Y);
    public static Position operator -(Position a, Position b) => new(a.X - b.X, a.Y - b.Y);

    public override string ToString() => string.Create(CultureInfo.InvariantCulture, $"({X:0.#}, {Y:0.#})");
}
