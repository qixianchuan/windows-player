#version 440
// sub.frag — R25：libass 字幕位图叠加
//
// 顶点阶段直接复用 yuv.vert（同一套全屏 quad 与 UV 翻转约定），
// 所以这里只提供片元阶段。纹理内容由 CPU 侧 AssRenderer 合成为：
//   - 与视频帧同尺寸的 RGBA8
//   - **预乘 alpha**（rgb 已乘以覆盖度×不透明度）
//   - 未覆盖像素 = (0,0,0,0)
// 因此混合模式必须是 src=One / dst=OneMinusSrcAlpha，见 VideoRhiItem 的 pipeline 设置。
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 fragColor;

layout(binding = 0) uniform sampler2D texSub;

void main()
{
    fragColor = texture(texSub, v_uv);
}
