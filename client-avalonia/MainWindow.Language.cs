using System.Linq;
using Avalonia.Controls;
using Avalonia.LogicalTree;

namespace PS5Suite
{
    public partial class MainWindow
    {
        private string _language = "";   // empty: never chosen, so English

        private void InitLanguage()
        {
            Loc.Use(_language);
            // One button in the header of the 3D look, one in the sidebar of the classic look.
            foreach (var button in new[] { LanguageButtonHeader, LanguageButtonSide })
            {
                button.ShowCurrent();
                button.Chosen += code =>
                {
                    if (code == Loc.Current) return;
                    _language = code;
                    Loc.Use(_language);
                    SaveSettings();
                };
            }
            Loc.Changed += OnLanguageChanged;
        }

        // Labels written in XAML follow by themselves; this is for what code draws or keeps.
        private void OnLanguageChanged()
        {
            LanguageButtonHeader.ShowCurrent();
            LanguageButtonSide.ShowCurrent();
            _xrayIndex = null;
            XraySearchPanel.IsVisible = false;
            UpdateXrayHeader();
            XrayConsole.InvalidateVisual();
            foreach (var control in this.GetLogicalDescendants().OfType<Control>()) Retranslate(control);
            // A closed list keeps the text it was chosen with: choose again. Only
            // the sort and filter lists, where choosing again changes nothing else.
            foreach (var box in new[] { GameSortComboBox, ProsperoCategoryComboBox, ProsperoSortComboBox, TrophySetSortComboBox })
            {
                int chosen = box.SelectedIndex;
                if (chosen < 0) continue;
                box.SelectedIndex = -1;
                box.SelectedIndex = chosen;
            }
        }

        // Code sets text only on controls that have a name; what was typed in a box is left alone.
        private static void Retranslate(Control control)
        {
            if (control.Name == null) return;
            switch (control)
            {
                case TextBlock block when block.Text is { } text && Loc.Again(text) is { } now: block.Text = now; break;
                case TextBox box when box.PlaceholderText is { } hint && Loc.Again(hint) is { } now: box.PlaceholderText = now; break;
                case ContentControl { Content: string content } holder when Loc.Again(content) is { } now: holder.Content = now; break;
            }
        }
    }
}
