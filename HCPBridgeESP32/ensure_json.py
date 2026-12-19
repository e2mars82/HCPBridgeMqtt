# ESPAsyncWebServer detects optional JSON support with __has_include. Make its
# header visible while compiling the library itself, not only application code.
Import('env')
import os
env.Append(CPPPATH=[os.path.join(env.subst('$PROJECT_LIBDEPS_DIR'), env['PIOENV'], 'ArduinoJson', 'src')])
