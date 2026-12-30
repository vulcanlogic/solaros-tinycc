"""Use the selected firmware checkout's built-in compiler integration."""
import os
from pathlib import Path

Import('env')

project = Path(env.subst('$PROJECT_DIR')).resolve()
firmware = Path(os.environ.get('SOLAROS_FIRMWARE_PROJECT_DIR', project.parents[2] / 'solar_os'))
script = firmware / 'scripts/platformio_cc.py'
exec(compile(script.read_text(), str(script), 'exec'))
