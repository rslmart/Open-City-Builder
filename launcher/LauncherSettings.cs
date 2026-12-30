using System.Text.Json;
using System.Text.Json.Serialization;

namespace OpenCityBuilder.Launcher;

/// <summary>The launcher's choice, kept in launcher.json (where: FilePath).</summary>
public sealed class LauncherSettings
{
    public string? GameFolder { get; set; }

    /// <summary>The save folder the player chose (regions, plug-ins, the game's settings), passed to the game as -UserDir; null =
    /// the default (Diagnostics.DefaultSaveFolder).</summary>
    public string? SaveFolder { get; set; }

    /// <summary>The chosen save folder the player started with after being told that it has none of their cities.</summary>
    public string? AcceptedSaveFolder { get; set; }

    /// <summary>The language the player chose, by the name the game's -l switch knows (GameLanguages); null = the game's own choice.</summary>
    public string? Language { get; set; }

    /// <summary>The newest crash report the launcher has already told the player about (its file name).</summary>
    public string? SeenCrashReport { get; set; }

    // Linux: $XDG_CONFIG_HOME/open-city-builder (~/.config/...); Windows: %APPDATA%\Open City Builder; macOS: ~/Library/Application
    // Support/Open City Builder (the wiki page Playing the Game lists every file the game and the launcher keep).
    static string FilePath
    {
        get
        {
            if (OperatingSystem.IsWindows())
                return Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData), "Open City Builder", "launcher.json");
            string home = Environment.GetEnvironmentVariable("HOME") ?? Environment.GetFolderPath(Environment.SpecialFolder.UserProfile);
            if (OperatingSystem.IsMacOS())
                return Path.Combine(home, "Library", "Application Support", "Open City Builder", "launcher.json");
            string? config = Environment.GetEnvironmentVariable("XDG_CONFIG_HOME");
            if (string.IsNullOrEmpty(config) || !Path.IsPathRooted(config)) config = Path.Combine(home, ".config");
            return Path.Combine(config, "open-city-builder", "launcher.json");
        }
    }

    public static LauncherSettings Load()
    {
        try { return JsonSerializer.Deserialize(File.ReadAllText(FilePath), SettingsJson.Default.LauncherSettings) ?? new(); }
        catch (Exception) { return new(); }
    }

    public void Save()
    {
        string path = FilePath;
        Directory.CreateDirectory(Path.GetDirectoryName(path)!);
        string temp = path + ".tmp";
        File.WriteAllText(temp, JsonSerializer.Serialize(this, SettingsJson.Default.LauncherSettings));
        File.Move(temp, path, overwrite: true);
    }
}

[JsonSourceGenerationOptions(WriteIndented = true)]
[JsonSerializable(typeof(LauncherSettings))]
internal sealed partial class SettingsJson : JsonSerializerContext;
