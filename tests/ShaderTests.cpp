#include <glad/gl.h>
#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>
#include "render/OpenGLAdapter.hpp"
#include "resources/ResourceManager.hpp"
#include "resources/ShaderLoader.hpp"
#include "logger/logger.hpp"
#include <fstream>
#include <thread>
#include <stdexcept>
#include <iostream>
struct Renderer : IRenderAdapter {
    glm::mat4 view{1}, projection{1}; int calls = 0; unsigned next=1; int released=0; std::thread::id main=std::this_thread::get_id();
    bool Init() override { return true; }
    void Clear(float,float,float,float) override {}
    void SwapBuffers() override {}
    void Shutdown() override {}
    void DrawMesh(const glm::mat4&,PrimitiveType,const glm::vec4&) override {}
    void SetCamera(const glm::mat4& v,const glm::mat4& p) override { view=v; projection=p; ++calls; }
    void ReloadShaders() override {}
    GPUMesh UploadMesh(const MeshData&) override { return {}; }
    void ReleaseMesh(GPUMesh&) override {}
    GPUTexture UploadTexture(const TextureData&) override { return {}; }
    void ReleaseTexture(GPUTexture&) override {}
    GPUShader CompileShader(const std::string& v,const std::string& f) override { if(std::this_thread::get_id()!=main) throw std::runtime_error("Wrong compile thread"); ++calls; if(v=="throw") throw std::runtime_error("Compile exception"); if(v=="unknown") throw 42; if(v=="bad" || f=="bad") return {0,"bad source"}; return {next++, {}}; }
    void ReleaseShader(GPUShader& gpu) override { if(std::this_thread::get_id()!=main) std::terminate(); ++released; gpu={}; }
    void DrawLoadedMesh(const GPUMesh&,const GPUTexture&,const GPUShader&,const glm::mat4&,const glm::vec4&) override {}
};

void check(bool v) { if(!v) throw std::runtime_error("Shader check failed"); }
void write(const std::string& p,const std::string& s) { std::ofstream f(p); f<<s; }
int main() {
 Logger::Init("shader-tests.log");
 check(glfwInit());
 glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
 glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR,3); glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR,3);
 auto window=glfwCreateWindow(32,32,"ShaderTests",nullptr,nullptr); check(window!=nullptr);
 glfwMakeContextCurrent(window); check(gladLoadGL(glfwGetProcAddress)!=0);
 {
 OpenGLAdapter gl(window);
 auto valid=gl.CompileShader("#version 330 core\nvoid main(){gl_Position=vec4(0);}","#version 330 core\nout vec4 color; void main(){color=vec4(1);}");
 check(valid.programId!=0); gl.ReleaseShader(valid);
 auto invalid=gl.CompileShader("bad GLSL", "bad GLSL"); check(!invalid.programId && !invalid.error.empty());
 auto link=gl.CompileShader("#version 330 core\nout vec3 value; void main(){value=vec3(1);gl_Position=vec4(0);}","#version 330 core\nin vec4 value; out vec4 color; void main(){color=value;}");
 check(!link.programId && !link.error.empty());
 }
 glfwDestroyWindow(window); glfwTerminate();
 std::filesystem::create_directories("shader-test-data");
 const std::string path="shader-test-data/model";
 write(path+".vert","vertex"); write(path+".frag","fragment");
 std::filesystem::last_write_time(path+".vert", std::filesystem::file_time_type::clock::now()+std::chrono::hours(1));
 auto read=ShaderLoader::ReadSources(path); check(read.error.empty() && !read.changed);
 Renderer renderer; JobSystem jobs; jobs.Init(2);
 ResourceManager resources(renderer,jobs); resources.InitPlaceholders();
 auto pump=[&] { for(int i=0;i<5000 && resources.GetLoadsInFlight();++i) { resources.PumpUploads(5); jobs.CollectFinished(); std::this_thread::sleep_for(std::chrono::milliseconds(1)); } check(resources.GetLoadsInFlight()==0); };
 auto r=resources.LoadAsync<ShaderProgram>(path); auto same=resources.LoadAsync<ShaderProgram>(path);
 check(r==same && r->state==ResourceState::Loading && r->data.gpu.programId);
 auto fallback=r->data.gpu.programId; pump(); check(r->state==ResourceState::Ready && r->data.gpu.programId!=fallback);
 auto good=r->data.gpu.programId;
 write(path+".frag","bad"); resources.ReloadModifiedShaders(); pump();
 check(r->state==ResourceState::Ready && r->data.gpu.programId==good && !r->data.reloadError.empty());
 int calls=renderer.calls; resources.ReloadModifiedShaders(); pump(); check(renderer.calls==calls);
 write(path+".frag","fixed fragment"); resources.ReloadModifiedShaders(); pump(); check(r->data.gpu.programId!=good && r->data.reloadError.empty());
 write(path+".vert","new vertex"); resources.ReloadModifiedShaders();
 while(!resources.GetPendingFinalizers()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
 write(path+".vert","newest vertex"); pump(); check(r->data.sources.vertex=="newest vertex");
 auto missing=resources.LoadAsync<ShaderProgram>("shader-test-data/missing"); pump();
 check(missing->state==ResourceState::Failed && missing->data.gpu.programId==fallback && !missing->data.error.empty());
 write(path+".frag",""); resources.ReloadModifiedShaders(); pump(); check(r->state==ResourceState::Ready && !r->data.reloadError.empty());
 write(path+".frag","valid again"); resources.ReloadModifiedShaders(); pump();
 same.reset(); std::thread release([r=std::move(r)]() mutable { r.reset(); }); release.join(); resources.PumpUploads(1); check(renderer.released>0);
 auto dropped=resources.LoadAsync<ShaderProgram>(path); dropped.reset(); pump();
 write(path+".vert","throw");
 auto throwing=resources.LoadAsync<ShaderProgram>(path); pump();
 check(throwing->state==ResourceState::Failed && !throwing->data.pending && throwing->data.error.find("Compile exception")!=std::string::npos);
 throwing.reset();
 write(path+".vert","unknown");
 throwing=resources.LoadAsync<ShaderProgram>(path); pump();
 check(throwing->state==ResourceState::Failed && !throwing->data.pending && !throwing->data.error.empty());
 throwing.reset(); write(path+".vert","valid vertex");
 auto pending=resources.LoadAsync<ShaderProgram>(path); resources.StopRequests(); jobs.Shutdown(); resources.DropPendingUploads();
 check(!pending->data.pending && resources.GetLoadsInFlight()==0 && resources.GetPendingFinalizers()==0);
 check(!resources.LoadAsync<ShaderProgram>(path)); pending.reset(); missing.reset(); resources.PumpUploads(1);
 {
 JobSystem sharedJobs; sharedJobs.Init(0);
 {
 ResourceManager temporary(renderer,sharedJobs); temporary.InitPlaceholders();
 auto abandoned=temporary.LoadAsync<ShaderProgram>(path); abandoned.reset();
 }
 check(!sharedJobs.IsShuttingDown());
 bool executed=false; sharedJobs.Submit([&] { executed=true; }); sharedJobs.WaitIdle(); check(executed);
 {
 ResourceManager cancelled(renderer,sharedJobs); cancelled.InitPlaceholders();
 auto queued=cancelled.LoadAsync<ShaderProgram>(path);
 check(cancelled.GetLoadsInFlight()==1);
 sharedJobs.Shutdown();
 cancelled.PumpUploads(1);
 check(queued->state==ResourceState::Failed && !queued->data.pending && cancelled.GetLoadsInFlight()==0);
 cancelled.PumpUploads(1); check(cancelled.GetLoadsInFlight()==0);
 queued.reset();
 auto rejected=cancelled.LoadAsync<ShaderProgram>(path);
 check(rejected->state==ResourceState::Failed && !rejected->data.pending && cancelled.GetLoadsInFlight()==0);
 rejected.reset();
 }
 }
 std::cout<<"Shader checks passed\n";
}
