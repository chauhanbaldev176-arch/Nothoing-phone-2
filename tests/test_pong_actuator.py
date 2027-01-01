"""What iOS plays on "Actuator" against what the motor is asked to do."""
import pathlib, subprocess, tempfile, unittest
ROOT = pathlib.Path(__file__).resolve().parents[1]
CODE = r'''
#include <assert.h>
#include "PongActuator.h"
int main(void) {
    PongActuator a = {0}; int n[4] = {0};
    for (int i = 0; i < 100; ++i) ++n[pong_actuator_step(&a, 100)];           /* noise: nothing */
    assert(n[0] == 100);
    assert(pong_actuator_step(&a, 20000) == PongActuatorClick && a.strength == 155);  /* a tap: one click, no buzz, no stop */
    for (int i = 0; i < 2; ++i) assert(pong_actuator_step(&a, 9000) == PongActuatorNothing);
    for (int i = 0; i < 5; ++i) assert(pong_actuator_step(&a, 0) == PongActuatorNothing);
    assert(pong_actuator_step(&a, 400) == PongActuatorClick && a.strength == 85);
    n[0] = n[1] = n[2] = n[3] = 0;                                            /* ringing: 2.5 s, then silence */
    for (int i = 0; i < 250; ++i) ++n[pong_actuator_step(&a, 32768)];
    assert(n[PongActuatorClick] == 0 && n[PongActuatorBuzz] == 3 && n[PongActuatorStop] == 0 && a.strength == 255);
    assert(pong_actuator_step(&a, 0) == PongActuatorNothing && pong_actuator_step(&a, 0) == PongActuatorStop && !a.on && !a.buzz);
}
'''
class Actuator(unittest.TestCase):
    def test_levels(self):
        with tempfile.TemporaryDirectory() as d:
            exe = pathlib.Path(d, 'a')
            subprocess.run(['cc', '-Wall', '-Wextra', '-Werror', '-I', ROOT / 'drivers/PongHaptic', '-x', 'c', '-', '-o', exe], input=CODE.encode(), check=True)
            subprocess.run([exe], check=True)
if __name__ == '__main__':
    unittest.main()
