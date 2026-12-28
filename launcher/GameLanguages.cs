namespace OpenCityBuilder.Launcher;

/// <summary>A language of the game: the name the launcher shows, the name the game's -l switch knows and its folder.</summary>
public sealed record GameLanguage(string Name, string SwitchName, string Folder)
{
    public override string ToString() => Name;
}

/// <summary>The languages an installed copy has. On Windows the installer writes the chosen language to the registry; the game asks
/// for nothing there on Linux and macOS and starts in English, so the launcher passes the choice with the game's own -l switch.</summary>
public static class GameLanguages
{
    static readonly GameLanguage[] All =
    [
        new("English (US)", "English", "English"),
        new("English (UK)", "UK English", "UKEnglsh"),
        new("Dansk", "Danish", "Danish"),
        new("Deutsch", "German", "German"),
        new("Español", "Spanish", "Spanish"),
        new("Français", "French", "French"),
        new("Italiano", "Italian", "Italian"),
        new("Nederlands", "Dutch", "Dutch"),
        new("Norsk", "Norwegian", "Norwgian"),
        new("Polski", "Polish", "Polish"),
        new("Português", "Portuguese", "Portuges"),
        new("Português (Brasil)", "Brazilian Portuguese", "Portgese"),
        new("Suomi", "Finnish", "Finnish"),
        new("Svenska", "Swedish", "Swedish"),
        new("Čeština", "Czech", "Czech"),
        new("Русский", "Russian", "Russian"),
        new("日本語", "Japanese", "Japanese"),
        new("한국어", "Korean", "Korean"),
        new("ไทย", "Thai", "Thai"),
        new("简体中文", "Simplified Chinese", "SChinese"),
        new("繁體中文", "Traditional Chinese", "TChinese"),
    ];

    /// <summary>The languages whose folder in <paramref name="gameFolder"/> holds a .dat file, as the game itself looks for them.</summary>
    public static List<GameLanguage> Find(string gameFolder)
    {
        try
        {
            string[] folders = Directory.GetDirectories(gameFolder);
            return All.Where(language => folders.Any(folder =>
                string.Equals(Path.GetFileName(folder), language.Folder, StringComparison.OrdinalIgnoreCase) &&
                Directory.EnumerateFiles(folder).Any(file => file.EndsWith(".dat", StringComparison.OrdinalIgnoreCase)))).ToList();
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { return []; }
    }

    /// <summary>True when the player's own arguments already choose a language (-l:NAME).</summary>
    public static bool ChosenIn(IEnumerable<string> arguments) =>
        arguments.Any(argument => argument.StartsWith("-l:", StringComparison.OrdinalIgnoreCase));
}
