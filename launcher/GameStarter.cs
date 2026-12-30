using System.Diagnostics;

namespace OpenCityBuilder.Launcher;

/// <summary>Starts the game (next to the launcher: sc4_game_linux, sc4_game.exe on Windows, sc4_game on macOS; or $OCB_GAME_BINARY)
/// on a PC game folder.</summary>
public static class GameStarter
{
    public static string GameBinary =>
        Environment.GetEnvironmentVariable("OCB_GAME_BINARY") is { Length: > 0 } binary
            ? binary
            : Path.Combine(AppContext.BaseDirectory, OperatingSystem.IsWindows() ? "sc4_game.exe" : OperatingSystem.IsMacOS() ? "sc4_game" : "sc4_game_linux");

    /// <summary>How long the launcher watches a started game: a game that stops with an error within this time failed to start,
    /// and the launcher window says so (with the end of the session log) instead of vanishing with it.</summary>
    public static readonly TimeSpan StartWatch = TimeSpan.FromSeconds(15);

    /// <summary>Starts the game and returns its process; throws when the binary cannot start.</summary>
    public static Process Start(string gameFolder, IReadOnlyList<string> arguments)
    {
        var start = new ProcessStartInfo(GameBinary) { UseShellExecute = false };
        foreach (string argument in arguments) start.ArgumentList.Add(argument);
        LauncherSettings settings = LauncherSettings.Load();
        if (settings.Language is { Length: > 0 } language && !GameLanguages.ChosenIn(arguments)) start.ArgumentList.Add("-l:" + language);
        if (settings.SaveFolder is { Length: > 0 } saves) start.ArgumentList.Add("-UserDir:" + saves);   // the game's own switch
        start.Environment["SC4_GAME_DIR"] = gameFolder;
        LauncherLog.Write("start: game folder " + gameFolder + ", save folder " + Diagnostics.SaveFolder +
                          (settings.SaveFolder is { Length: > 0 } ? "" : " (the default)") + ", game " + GameBinary);
        return Process.Start(start) ?? throw new InvalidOperationException("The game did not start: " + GameBinary);
    }

    /// <summary>Waits up to StartWatch for the game: a text for the player when it stopped with an error in that time, else null.</summary>
    public static async Task<string?> WatchStartAsync(Process game, DateTime startedUtc)
    {
        using (game)
        {
            using var timeout = new CancellationTokenSource(StartWatch);
            try { await game.WaitForExitAsync(timeout.Token); }
            catch (OperationCanceledException) { return null; }   // still running: started
            if (game.ExitCode == 0) return null;
            LauncherLog.Write("the game stopped while starting, exit code " + game.ExitCode);
            string tail = Diagnostics.SessionTail(startedUtc, 8);
            return $"The game stopped while starting (exit code {game.ExitCode})." +
                   (tail.Length > 0 ? " The end of its log:\n" + tail : "") +
                   "\nDiagnostics… saves the logs for a bug report.";
        }
    }

    /// <summary>A text about a crash report the player has not been told about yet (and marks it told), else null.</summary>
    public static string? UnseenCrashNotice()
    {
        FileInfo? report = Diagnostics.NewestCrashReport();
        LauncherSettings settings = LauncherSettings.Load();
        if (report is null || report.Name == settings.SeenCrashReport) return null;
        settings.SeenCrashReport = report.Name;
        settings.Save();
        return "The game crashed on " + report.LastWriteTime.ToString("g") + ". Diagnostics… saves its report and the logs " +
               "for a bug report.";
    }
}
