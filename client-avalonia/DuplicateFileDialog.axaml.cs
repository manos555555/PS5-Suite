using System;
using Avalonia.Controls;
using Avalonia.Interactivity;

namespace PS5Suite
{
    public partial class DuplicateFileDialog : UserControl, OverlayDialogs.IOverlayClosable
    {
        /// <summary>Raised when the view wants its host overlay to close.</summary>
        public event Action? RequestClose;

        public enum FileAction { Replace, Skip, ReplaceAll, SkipAll }
        public FileAction UserAction { get; private set; } = FileAction.Skip;

        public DuplicateFileDialog()
        {
            InitializeComponent();
        }

        public DuplicateFileDialog(string fileName, long localSize, long remoteSize) : this()
        {
            FileNameText.Text = fileName;
            LocalSizeText.Text = Loc.T("Local file size: {0}", FileUtils.FormatFileSize(localSize));
            RemoteSizeText.Text = Loc.T("Remote file size: {0}", FileUtils.FormatFileSize(remoteSize));
        }

        private void ReplaceButton_Click(object? sender, RoutedEventArgs e)
        {
            UserAction = FileAction.Replace;
            RequestClose?.Invoke();
        }

        private void SkipButton_Click(object? sender, RoutedEventArgs e)
        {
            UserAction = FileAction.Skip;
            RequestClose?.Invoke();
        }

        private void ReplaceAllButton_Click(object? sender, RoutedEventArgs e)
        {
            UserAction = FileAction.ReplaceAll;
            RequestClose?.Invoke();
        }

        private void SkipAllButton_Click(object? sender, RoutedEventArgs e)
        {
            UserAction = FileAction.SkipAll;
            RequestClose?.Invoke();
        }
    }
}
