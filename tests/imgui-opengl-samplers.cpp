// Integration fixture using the Dear ImGui GLFW and OpenGL3 backends.
#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>
#include <windows.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include "imgui.h"
#include "imgui_impl_glfw.h"
#include "imgui_impl_opengl3.h"
#include <array>
#include <cstdio>

namespace {
PFNGLBINDSAMPLERPROC bind_sampler = nullptr;

void sampler_callback(const ImDrawList*, const ImDrawCmd* command)
{
    bind_sampler(0, *static_cast<const GLuint*>(command->UserCallbackData));
}

ImVec2 image(GLuint texture, const GLuint& sampler, const GLuint& default_sampler)
{
    auto* draw = ImGui::GetWindowDrawList();
    draw->AddCallback(sampler_callback, const_cast<GLuint*>(&sampler));
    ImGui::Image(static_cast<ImTextureID>(texture), ImVec2(160, 128));
    const auto position = ImGui::GetItemRectMin();
    draw->AddCallback(sampler_callback, const_cast<GLuint*>(&default_sampler));
    return position;
}

std::array<GLubyte, 4> sample(ImVec2 position, int height)
{
    std::array<GLubyte, 4> pixel{};
    glReadPixels(static_cast<int>(position.x) + 60, height - 65 - static_cast<int>(position.y),
                 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel.data());
    return pixel;
}
}

int main()
{
    if (!glfwInit()) return 1;
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 2);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GLFW_TRUE);
    auto* window = glfwCreateWindow(520, 430, "Dear ImGui OpenGL sampler comparison", nullptr, nullptr);
    if (!window) return 2;
    glfwMakeContextCurrent(window);
    if (!glfwExtensionSupported("GL_ARB_sampler_objects")) return 3;
    const auto gen = reinterpret_cast<PFNGLGENSAMPLERSPROC>(glfwGetProcAddress("glGenSamplers"));
    const auto set = reinterpret_cast<PFNGLSAMPLERPARAMETERIPROC>(glfwGetProcAddress("glSamplerParameteri"));
    bind_sampler = reinterpret_cast<PFNGLBINDSAMPLERPROC>(glfwGetProcAddress("glBindSampler"));
    if (!gen || !set || !bind_sampler) return 4;
    GLuint samplers[2]{}, texture = 0, default_sampler = 0;
    gen(2, samplers);
    set(samplers[0], GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    set(samplers[0], GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    set(samplers[1], GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    set(samplers[1], GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    const GLubyte data[] = {255, 0, 0, 255, 0, 0, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 2, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, data);

    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    if (!ImGui_ImplGlfw_InitForOpenGL(window, true) || !ImGui_ImplOpenGL3_Init("#version 150")) return 5;
    bool reported = false;
    int count = 0;
    while (!glfwWindowShouldClose(window)) {
        glfwPollEvents();
        int width, height;
        glfwGetFramebufferSize(window, &width, &height);
        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(10, 10));
        ImGui::SetNextWindowSize(ImVec2(500, 400));
        ImGui::Begin("One texture, two samplers");
        ImGui::TextUnformatted("Nearest filtering");
        const auto left = image(texture, samplers[0], default_sampler);
        ImGui::TextUnformatted("Linear filtering");
        const auto right = image(texture, samplers[1], default_sampler);
        if (ImGui::Button("Increment")) {
            std::printf("IMGUI_SAMPLER_CLICK %d\n", ++count);
            std::fflush(stdout);
        }
        ImGui::SameLine();
        ImGui::Text("Count %d", count);
        ImGui::End();
        ImGui::Render();
        glViewport(0, 0, width, height);
        glClearColor(0.1f, 0.1f, 0.1f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        if (!reported) {
            const auto point = sample(left, height);
            const auto linear = sample(right, height);
            const auto error = glGetError();
            reported = true;
            if (point[0] < 252 || point[2] > 3 || linear[0] < 186 || linear[0] > 197 ||
                linear[2] < 58 || linear[2] > 70 || error != GL_NO_ERROR) {
                std::printf("IMGUI_SAMPLER_FAIL nearest=%u,%u linear=%u,%u GL=%#x\n",
                            point[0], point[2], linear[0], linear[2], error);
                return 6;
            }
            std::printf("IMGUI_SAMPLER_OK nearest=%u,%u linear=%u,%u\n", point[0], point[2], linear[0], linear[2]);
            std::fflush(stdout);
        }
        glfwSwapBuffers(window);
        Sleep(20);
    }
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
    glfwDestroyWindow(window);
    glfwTerminate();
    return 0;
}
