namespace OpenCityBuilder.Launcher;

/// <summary>Whether a save folder holds the player's own cities. The game copies its stock regions into every new save folder, so
/// a city counts only when the game's own Regions folder has no file of the same name and size.</summary>
public static class SaveFolders
{
    public static bool HasOwnCities(string saveFolder, string? gameFolder)
    {
        try
        {
            string regions = Path.Combine(saveFolder, "Regions");
            if (!Directory.Exists(regions)) return false;
            string? stock = gameFolder is null ? null : Path.Combine(gameFolder, "Regions");
            foreach (string city in Directory.EnumerateFiles(regions, "*.sc4", SearchOption.AllDirectories))
            {
                var original = stock is null ? null : new FileInfo(Path.Combine(stock, Path.GetRelativePath(regions, city)));
                if (original is not { Exists: true } || original.Length != new FileInfo(city).Length) return true;
            }
            return false;
        }
        catch (Exception) { return false; }
    }

    /// <summary>What to tell the player before a start with a chosen save folder that has none of their cities while the default one
    /// does, else null. Asked once per folder (LauncherSettings.AcceptedSaveFolder).</summary>
    public static string? MissingCitiesNotice(string gameFolder)
    {
        LauncherSettings settings = LauncherSettings.Load();
        if (settings.SaveFolder is not { Length: > 0 } chosen || chosen == settings.AcceptedSaveFolder) return null;
        if (HasOwnCities(chosen, gameFolder) || !HasOwnCities(Diagnostics.DefaultSaveFolder, gameFolder)) return null;
        return "The save folder " + chosen + " has none of your cities. Your cities are in " + Diagnostics.DefaultSaveFolder +
               ". Press Default to use them, or press Play to start with this folder anyway.";
    }
}
