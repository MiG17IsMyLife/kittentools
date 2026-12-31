#include "sanwa29pfx.h"
#include "../log/log.h"

/* From the documents of the monitor and of its tube, Chunghwa A68AKY13X:
 *   TUBE_GAMMA  the tube's drive curves rise by 2.44 to 2.50 (Technical Data, 2L)
 *   WHITE       white balance x 0.275 y 0.285 (29PFX, 2-6) in the levels of an sRGB display
 *   FALLOFF     light at the sides 60 %, top and bottom 69 %, corners 51 % of the centre, measured on one tube
 *               (Daewoo report PK032-0054)
 *   SPOT        size of a pixel's spot squared, in pixels: the pixel's width, the 25 MHz bandwidth (29PFX) and the beam.
 *               推測: the beam's 0.30 pixels and 0.42 lines; the documents give no size. */
static const char *const FRAGMENT_SHADER =
    "#version 120\n"
    "const float TUBE_GAMMA = 2.46;\n"
    "const vec3 WHITE = vec3(0.553, 0.678, 1.0);\n"
    "const vec3 FALLOFF = vec3(-0.403, -0.305, 0.220);\n"
    "const vec2 SPOT = vec2(0.0833 + 0.0180 + 0.0900, 0.1764);\n"
    "uniform sampler2D picture;\n"
    "uniform vec2 pictureSize, origin, size;\n"
    "vec3 toSignal(vec3 v)\n"
    "{\n"
    "    return mix(v * 12.92, 1.055 * pow(v, vec3(1.0 / 2.4)) - 0.055, step(0.0031308, v));\n"
    "}\n"
    "void main()\n"
    "{\n"
    "    vec2 screen = (gl_FragCoord.xy - origin) / size;\n"
    "    vec2 at = screen * pictureSize;\n"
    "    vec2 outputPixel = pictureSize / size;\n"
    "    vec2 spot = SPOT + outputPixel * outputPixel / 12.0;\n"
    "    vec3 sum = vec3(0.0);\n"
    "    float across = 0.0;\n"
    "    for (int x = -1; x <= 1; x++)\n"
    "    {\n"
    "        float column = floor(at.x) + float(x) + 0.5;\n"
    "        float weight = exp(-0.5 * (column - at.x) * (column - at.x) / spot.x);\n"
    "        across += weight;\n"
    "        for (int y = -1; y <= 1; y++)\n"
    "        {\n"
    "            float line = floor(at.y) + float(y) + 0.5;\n"
    "            float beam = exp(-0.5 * (line - at.y) * (line - at.y) / spot.y) / sqrt(6.2832 * spot.y);\n"
    "            sum += weight * beam * pow(texture2D(picture, vec2(column, line) / pictureSize).rgb, vec3(TUBE_GAMMA));\n"
    "        }\n"
    "    }\n"
    "    vec2 edge = (screen * 2.0 - 1.0) * (screen * 2.0 - 1.0);\n"
    "    float evenness = 1.0 + dot(FALLOFF, vec3(edge, edge.x * edge.y));\n"
    "    gl_FragColor = vec4(toSignal(min(sum / across, 1.0) * evenness * WHITE), 1.0);\n"
    "}\n";

static void attach(GLuint program, GLenum kind, const char *source)
{
    GLuint shader = glCreateShader(kind);
    glShaderSource(shader, 1, &source, NULL);
    glCompileShader(shader);
    glAttachShader(program, shader);
    glDeleteShader(shader);
}

static GLuint create_program(void)
{
    GLint ok = GL_FALSE;
    GLuint program = glCreateProgram();
    attach(program, GL_VERTEX_SHADER, "#version 120\nvoid main() { gl_Position = gl_Vertex; }\n");
    attach(program, GL_FRAGMENT_SHADER, FRAGMENT_SHADER);
    glLinkProgram(program);
    glGetProgramiv(program, GL_LINK_STATUS, &ok);
    if (ok)
        return program;

    char text[1024] = "";
    glGetProgramInfoLog(program, sizeof(text), NULL, text);
    log_error(plfMisc, "Monitor effect: not available on this GPU: %s", text);
    glDeleteProgram(program);
    return 0;
}

static GLuint create_texture(void)
{
    GLuint texture = 0;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return texture;
}

static void set_vec2(GLuint program, const char *name, int x, int y)
{
    glUniform2f(glGetUniformLocation(program, name), (GLfloat)x, (GLfloat)y);
}

bool sanwa29pfx_draw(GLuint source, int sourceWidth, int sourceHeight, int x, int y, int width, int height)
{
    static bool created;
    static GLuint program, picture;
    if (created && !program)
        return false;

    GLint gameProgram = 0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &gameProgram);
    glPushAttrib(GL_ALL_ATTRIB_BITS);
    glActiveTexture(GL_TEXTURE0);
    if (!created)
    {
        created = true;
        program = create_program();
        picture = create_texture();
    }
    if (program)
    {
        glBindTexture(GL_TEXTURE_2D, picture);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, source);
        glCopyTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 0, 0, sourceWidth, sourceHeight, 0);

        glDisable(GL_ALPHA_TEST);
        glDisable(GL_BLEND);
        glDisable(GL_COLOR_LOGIC_OP);
        glDisable(GL_CULL_FACE);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_STENCIL_TEST);
        glDisable(GL_FRAMEBUFFER_SRGB);
        glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
        glViewport(x, y, width, height);
        glUseProgram(program);
        set_vec2(program, "pictureSize", sourceWidth, sourceHeight);
        set_vec2(program, "origin", x, y);
        set_vec2(program, "size", width, height);
        glRecti(-1, -1, 1, 1);
        glUseProgram((GLuint)gameProgram);
    }
    glPopAttrib();
    return program != 0;
}
