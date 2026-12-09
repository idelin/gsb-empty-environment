"""确保从仓库根目录运行测试时可以导入 ``ring_attention`` 包。"""

import os
import sys

ROOT = os.path.dirname(os.path.abspath(__file__))
if ROOT not in sys.path:
    sys.path.insert(0, ROOT)
