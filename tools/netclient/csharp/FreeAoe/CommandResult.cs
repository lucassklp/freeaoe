namespace FreeAoe;

/// <summary>
/// The server's answer to an action. A refusal is normal (a blocked spot, too little wood...):
/// <see cref="Code"/> and <see cref="Detail"/> say why. Use <c>EnsureOk()</c> to turn refusals into exceptions.
/// </summary>
public record CommandResult(ResultCode Code, string Detail)
{
    public bool Ok => Code == ResultCode.Ok;

    /// <summary>The name in the server's log, e.g. "invalid_position".</summary>
    public string CodeName => Code.Name();

    internal uint CreatedId { get; init; }

    internal static CommandResult Refused(ResultCode code, string detail) => new(code, detail);

    public sealed override string ToString() => Detail.Length > 0 ? $"{CodeName} ({Detail})" : CodeName;
}

/// <summary>The answer to a build order. When accepted, <see cref="Foundation"/> is the new building.</summary>
public sealed record BuildResult(ResultCode Code, string Detail, Building? Foundation) : CommandResult(Code, Detail);

public static class CommandResultExtensions
{
    /// <summary>Throws <see cref="CommandRefusedException"/> unless the server accepted it.</summary>
    public static T EnsureOk<T>(this T result) where T : CommandResult =>
        result.Ok ? result : throw new CommandRefusedException(result);

    /// <summary><c>await villager.MoveAsync(to).EnsureOk();</c></summary>
    public static async Task<T> EnsureOk<T>(this Task<T> task) where T : CommandResult => (await task).EnsureOk();
}

public sealed class CommandRefusedException(CommandResult result) : Exception($"the server refused the command: {result}")
{
    public CommandResult Result { get; } = result;
}

/// <summary>The server did not let us join.</summary>
public sealed class RejectedException(RejectReason reason, string message) : Exception(message)
{
    public RejectReason Reason { get; } = reason;
}

/// <summary>The connection was reset while a command was on its way: it may or may not have run.</summary>
public sealed class ConnectionLostException(string message) : Exception(message);
