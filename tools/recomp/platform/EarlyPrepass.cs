// config.txt: early_prepass = 1. URP draws the depth prepass and the lit pass as two parts of one render pass, and the loader can hand work
// to the GPU only between render passes (early_submit, engine_patch.c). So the GPU waited until the lit pass had been recorded as well.
// Here an empty pass stands between the two: Unity ends the render pass after the prepass, the loader hands it over, and the lit pass
// follows in a render pass of its own that takes over the depth. The same draws in the same order, so the picture stays the same. Off by default.
using System;
using UnityEngine;
using UnityEngine.Rendering;
using UnityEngine.Rendering.RenderGraphModule;
using UnityEngine.Rendering.Universal;

namespace PeakNx
{
    sealed class EarlyPrepass : ScriptableRenderPass
    {
        static EarlyPrepass pass;               // null: never asked for
        internal static bool On;                // AbTest changes it

        internal static void Read() => Switch(Environment.GetEnvironmentVariable("PEAKNX_EARLY_PREPASS") == "1");

        internal static void Switch(bool on)
        {
            On = on;
            if (!on || pass != null) return;
            pass = new EarlyPrepass { renderPassEvent = RenderPassEvent.AfterRenderingPrePasses };
            RenderPipelineManager.beginCameraRendering += Add;
        }

        static void Add(ScriptableRenderContext context, Camera camera)
        {
            if (On && camera.cameraType == CameraType.Game && camera.TryGetComponent(out UniversalAdditionalCameraData data) && data.renderType == CameraRenderType.Base)
                data.scriptableRenderer.EnqueuePass(pass);
        }

        sealed class Nothing { }
        static readonly BaseRenderFunc<Nothing, UnsafeGraphContext> none = (data, context) => { };

        public override void RecordRenderGraph(RenderGraph graph, ContextContainer frame)
        {
            using var builder = graph.AddUnsafePass<Nothing>("PeakNx early prepass", out _);
            builder.AllowPassCulling(false);
            builder.SetRenderFunc(none);
        }
    }
}
