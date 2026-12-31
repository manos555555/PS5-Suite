using Avalonia.Styling;

namespace PS5Suite
{
    /// <summary>The "X-ray" look. It inherits the dark theme, so every brush it
    /// does not override stays as in the classic look (see App.axaml).</summary>
    public static class SuiteTheme
    {
        public static ThemeVariant Xray { get; } = new("Xray", ThemeVariant.Dark);
    }
}
