import time
import math
import os

print(f"Starting CPU stress test... PID: {os.getpid()}")
start_time = time.time()
duration = 30  # Run for 30 seconds

while time.time() - start_time < duration:
    # Burn CPU
    [math.sqrt(i) for i in range(10000)]
    
print("Stress test complete.")
