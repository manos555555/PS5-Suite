#if ANDROID
using System;
using Android.Views;

namespace PS5Suite
{
    internal sealed class AndroidVideoSurface : Java.Lang.Object, ISurfaceHolderCallback
    {
        private SurfaceView? _view;
        private Surface? _surface;

        public Surface? Surface => _surface;
        public event Action<Surface>? SurfaceReady;
        public event Action? SurfaceGone;

        public SurfaceView CreateView(global::Android.Content.Context ctx)
        {
            _view = new SurfaceView(ctx);
            _view.Holder!.AddCallback(this);
            return _view;
        }

        public void SurfaceCreated(ISurfaceHolder holder)
        {
            _surface = holder.Surface;
            if (_surface != null) SurfaceReady?.Invoke(_surface);
        }

        public void SurfaceChanged(ISurfaceHolder holder,
            global::Android.Graphics.Format format, int w, int h) { }

        public void SurfaceDestroyed(ISurfaceHolder holder)
        {
            _surface = null;
            SurfaceGone?.Invoke();
        }

        public void Inject(global::Android.App.Activity act)
        {
            if (_view == null) CreateView(act);
            var content = act.FindViewById<ViewGroup>(global::Android.Resource.Id.Content);
            if (content == null || _view == null) return;
            content.AddView(_view, 0,
                new ViewGroup.LayoutParams(
                    ViewGroup.LayoutParams.MatchParent,
                    ViewGroup.LayoutParams.MatchParent));
        }

        public void Remove()
        {
            if (_view?.Parent is ViewGroup parent)
                parent.RemoveView(_view);
        }

        public static SurfaceView? FindAvaloniaSurface(global::Android.App.Activity act)
        {
            var content = act.FindViewById<ViewGroup>(global::Android.Resource.Id.Content);
            if (content == null) return null;
            return FindSv(content);
        }

        private static SurfaceView? FindSv(ViewGroup vg)
        {
            for (int i = 0; i < vg.ChildCount; i++)
            {
                var c = vg.GetChildAt(i);
                if (c is SurfaceView sv) return sv;
                if (c is ViewGroup cvg)
                {
                    var r = FindSv(cvg);
                    if (r != null) return r;
                }
            }
            return null;
        }
    }
}
#endif
