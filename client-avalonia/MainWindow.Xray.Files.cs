using System.Collections.Generic;
using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Layout;
using Avalonia.Media;

namespace PS5Suite
{
    // Page 2 of the 3D look, File Transfer. Its controls stay where they are;
    // the panels that hold them are made solid and turned in space.
    public partial class MainWindow
    {
        private bool _storageCompact;
        private readonly Dictionary<TextBlock, double> _captionWidths = new();

        private void BuildFilesStand()
        {
            var relief = NewStand(PageFiles, () => PageFiles.IsVisible, FilesRelief).Relief;
            var storage = Color.Parse("#2F9BFF");
            var local = Color.Parse("#5AFFC0");
            var console = Color.Parse("#B48CFF");
            relief.Add(StorageInfoPanel, storage, 0, .16);
            relief.Add(ProfilePane, storage, 0, .14);
            relief.Add(LocalFilesPane, local, .15, .03, busy: Open(LocalFilesListBox));
            relief.Add(Ps5FilesPane, console, -.15, .03, busy: Open(PS5FilesListBox, FavoritesComboBox));
            relief.Add(FileActions, console, -.12, -.10, solid: false);
        }
        // On a phone the storage figures sit two to a line, so that the file
        // lists under them keep their room.
        private void CompactStorage(bool compact)
        {
            if (compact == _storageCompact) return;
            _storageCompact = compact;
            foreach (var pair in StorageInfoGrid.Children.OfType<StackPanel>())
            {
                pair.Orientation = compact ? Orientation.Horizontal : Orientation.Vertical;
                pair.Spacing = compact ? 14 : 0;
                foreach (var line in pair.Children.OfType<StackPanel>())
                {
                    var caption = (TextBlock)line.Children[0];
                    if (compact)
                    {
                        _captionWidths[caption] = caption.Width;
                        caption.Width = double.NaN;
                        line.Spacing = 5;
                    }
                    else
                    {
                        caption.Width = _captionWidths.GetValueOrDefault(caption, caption.Width);
                        line.Spacing = 0;
                    }
                }
            }
            StorageInfoPanel.Padding = new Thickness(compact ? 8 : 15);
            StorageInfoPanel.Margin = new Thickness(0, 0, 0, compact ? 8 : 15);
            StorageBar.Height = compact ? 18 : double.NaN;
            StorageBar.Margin = new Thickness(0, compact ? 2 : 8, 0, 0);
        }
    }
}