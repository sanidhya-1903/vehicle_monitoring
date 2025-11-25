#include <stdio.h>
#include <stdlib.h>
#include <windows.h>
#include <time.h>
#include <math.h>

// Data structures
typedef struct {
    float battery_percent;
    float wheel_speed_kmh;
    float temperature_c;
    DWORD timestamp_ms;
} SensorData;

typedef struct {
    SensorData current_data;
    SensorData last_sent_data;
    float total_distance_km;
    float top_speed_kmh;
    int is_moving;
    int cloud_send_pending;
    int critical_alert_sent;
    int stop_requested;
    DWORD last_cloud_send_ms;
    
    CRITICAL_SECTION cs;
    HANDLE data_ready_event;
} AppState;

AppState app_state;

DWORD get_current_time_ms() {
    return GetTickCount();
}

// Simulated sensor reading function
SensorData read_sensor_data() {
    SensorData data;
    data.timestamp_ms = get_current_time_ms();
    
    // Simulate realistic sensor values
    static float battery_drain_rate = 0.001f;
    static int wheel_rotation = 0;
    
    // Simulate battery discharge
    static float battery = 100.0f;
    battery -= battery_drain_rate + ((rand() % 100) / 100000.0f);
    if (battery < 0) battery = 0;
    data.battery_percent = battery;
    
    // Simulate wheel speed
    wheel_rotation = (wheel_rotation + 1) % 500;
    if (wheel_rotation < 400) {
        data.wheel_speed_kmh = 20.0f + (rand() % 200) / 10.0f;
    } else {
        data.wheel_speed_kmh = 0;
    }
    
    // Simulate temperature
    static float temperature = 25.0f;
    float temp_change = (rand() % 100 - 50) / 100.0f;
    temperature += temp_change;
    if (temperature < 20.0f) temperature = 20.0f;
    if (temperature > 80.0f) temperature = 80.0f;
    data.temperature_c = temperature;
    
    return data;
}

// Simulated cloud send function
int send_to_cloud(const SensorData* data, float total_distance, float top_speed, int is_critical) {
    printf("SENDING TO CLOUD%s:\n", is_critical ? " [CRITICAL ALERT]" : "");
    printf("  Battery: %.1f%%\n", data->battery_percent);
    printf("  Wheel Speed: %.1f km/h\n", data->wheel_speed_kmh);
    printf("  Temperature: %.1f°C\n", data->temperature_c);
    printf("  Total Distance: %.3f km\n", total_distance);
    printf("  Top Speed: %.1f km/h\n", top_speed);
    printf("  Timestamp: %lu ms\n", data->timestamp_ms);
    
    // Simulate network delay (1-3 seconds for demo)
    int delay_ms = 1000 + (rand() % 2000);
    Sleep(delay_ms);
    
    // Simulate occasional failures (20% failure rate)
    if ((rand() % 5) == 0) {
        printf("  [CLOUD SEND FAILED - will retry]\n");
        return 0; // FAILURE
    }
    
    printf("  [CLOUD SEND SUCCESS]\n");
    return 1; // SUCCESS
}

// Fast loop thread - reads sensor data at 100Hz
DWORD WINAPI fast_loop_thread(LPVOID arg) {
    const int SAMPLE_INTERVAL_MS = 10; // 100Hz = 10ms per sample
    
    while (1) {
        // Check if we should stop
        EnterCriticalSection(&app_state.cs);
        if (app_state.stop_requested) {
            LeaveCriticalSection(&app_state.cs);
            break;
        }
        LeaveCriticalSection(&app_state.cs);
        
        SensorData new_data = read_sensor_data();
        
        EnterCriticalSection(&app_state.cs);
        
        // Update current data
        app_state.current_data = new_data;
        
        // Calculate distance and update top speed
        float time_hours = SAMPLE_INTERVAL_MS / 1000.0f / 3600.0f;
        float distance_km = app_state.current_data.wheel_speed_kmh * time_hours;
        app_state.total_distance_km += distance_km;
        
        if (app_state.current_data.wheel_speed_kmh > app_state.top_speed_kmh) {
            app_state.top_speed_kmh = app_state.current_data.wheel_speed_kmh;
        }
        
        // Update moving state
        app_state.is_moving = (app_state.current_data.wheel_speed_kmh > 1.0f);
        
        // Reset critical alert flag when temperature drops
        if (app_state.current_data.temperature_c <= 70.0f) {
            app_state.critical_alert_sent = 0;
        }
        
        // Signal that new data is available
        SetEvent(app_state.data_ready_event);
        
        LeaveCriticalSection(&app_state.cs);
        
        // Sleep for 10ms to maintain 100Hz
        Sleep(SAMPLE_INTERVAL_MS);
    }
    
    printf("Fast loop thread stopped\n");
    return 0;
}

// Slow loop thread - handles cloud communication
DWORD WINAPI slow_loop_thread(LPVOID arg) {
    while (1) {
        // Wait for data with timeout (100ms)
        DWORD wait_result = WaitForSingleObject(app_state.data_ready_event, 100);
        
        EnterCriticalSection(&app_state.cs);
        
        // Check if we should stop
        if (app_state.stop_requested) {
            LeaveCriticalSection(&app_state.cs);
            break;
        }
        
        // Check if we need to send data
        int should_send = 0;
        int is_critical = 0;
        DWORD current_time = get_current_time_ms();
        
        // Critical temperature alert
        if (app_state.current_data.temperature_c > 70.0f && !app_state.critical_alert_sent) {
            should_send = 1;
            is_critical = 1;
            app_state.critical_alert_sent = 1;
            printf("*** CRITICAL TEMPERATURE ALERT: %.1f°C ***\n", app_state.current_data.temperature_c);
        }
        
        // Check regular send conditions if no critical alert
        if (!should_send) {
            if (app_state.is_moving) {
                // Send every second when moving
                if (current_time - app_state.last_cloud_send_ms >= 1000) {
                    should_send = 1;
                }
            } else {
                // Send on battery % change when idle
                float battery_diff = fabs(app_state.current_data.battery_percent - 
                                        app_state.last_sent_data.battery_percent);
                if (battery_diff >= 0.1f) {
                    should_send = 1;
                }
            }
        }
        
        // Send data if needed and not already pending
        if (should_send && !app_state.cloud_send_pending) {
            app_state.cloud_send_pending = 1;
            
            // Store data locally for sending
            SensorData send_data = app_state.current_data;
            float total_distance = app_state.total_distance_km;
            float top_speed = app_state.top_speed_kmh;
            
            LeaveCriticalSection(&app_state.cs);
            
            // Send with retry logic
            int success = 0;
            int retry_count = 0;
            const int MAX_RETRIES = 3;
            
            while (!success && retry_count < MAX_RETRIES) {
                success = send_to_cloud(&send_data, total_distance, top_speed, is_critical);
                retry_count++;
                
                if (!success && retry_count < MAX_RETRIES) {
                    printf("Retrying cloud send (%d/%d)...\n", retry_count, MAX_RETRIES);
                    Sleep(1000);
                }
            }
            
            EnterCriticalSection(&app_state.cs);
            if (success) {
                app_state.last_sent_data = send_data;
                app_state.last_cloud_send_ms = get_current_time_ms();
            } else {
                printf("Failed to send to cloud after %d attempts\n", MAX_RETRIES);
            }
            app_state.cloud_send_pending = 0;
        } else {
            LeaveCriticalSection(&app_state.cs);
        }
        
        // Reset the event if it was signaled
        if (wait_result == WAIT_OBJECT_0) {
            ResetEvent(app_state.data_ready_event);
        }
    }
    
    printf("Slow loop thread stopped\n");
    return 0;
}

// Monitoring thread - prints status periodically
DWORD WINAPI monitor_thread(LPVOID arg) {
    while (1) {
        // Check if we should stop
        EnterCriticalSection(&app_state.cs);
        if (app_state.stop_requested) {
            LeaveCriticalSection(&app_state.cs);
            break;
        }
        
        // Print status every 5 seconds
        static DWORD last_status_time = 0;
        DWORD current_time = get_current_time_ms();
        
        if (current_time - last_status_time >= 5000) {
            printf("\n=== SYSTEM STATUS ===\n");
            printf("Battery: %.1f%%\n", app_state.current_data.battery_percent);
            printf("Wheel Speed: %.1f km/h\n", app_state.current_data.wheel_speed_kmh);
            printf("Temperature: %.1f°C\n", app_state.current_data.temperature_c);
            printf("Total Distance: %.3f km\n", app_state.total_distance_km);
            printf("Top Speed: %.1f km/h\n", app_state.top_speed_kmh);
            printf("Vehicle State: %s\n", app_state.is_moving ? "MOVING" : "IDLE");
            printf("Cloud Send Pending: %s\n", app_state.cloud_send_pending ? "YES" : "NO");
            printf("Critical Alert: %s\n", app_state.critical_alert_sent ? "ACTIVE" : "INACTIVE");
            printf("====================\n\n");
            last_status_time = current_time;
        }
        
        LeaveCriticalSection(&app_state.cs);
        Sleep(1000);
    }
    
    printf("Monitor thread stopped\n");
    return 0;
}

// Console handler for graceful shutdown
BOOL WINAPI console_handler(DWORD signal) {
    if (signal == CTRL_C_EVENT) {
        printf("\nCtrl+C received, shutting down...\n");
        EnterCriticalSection(&app_state.cs);
        app_state.stop_requested = 1;
        SetEvent(app_state.data_ready_event); // Wake up slow thread
        LeaveCriticalSection(&app_state.cs);
        return TRUE;
    }
    return FALSE;
}

int main() {
    printf("Starting Embedded Vehicle Monitoring System (Windows Compatible Version)...\n");
    printf("Sensor Rate: 100Hz\n");
    printf("Cloud Send: Every 1s when moving, on battery change when idle\n");
    printf("Critical Alert: Temperature > 70°C\n");
    printf("Press Ctrl+C to stop\n\n");
    
    // Initialize app state
    memset(&app_state, 0, sizeof(AppState));
    app_state.current_data = read_sensor_data();
    app_state.last_sent_data = app_state.current_data;
    app_state.stop_requested = 0;
    app_state.last_cloud_send_ms = get_current_time_ms();
    
    // Initialize synchronization primitives
    InitializeCriticalSection(&app_state.cs);
    app_state.data_ready_event = CreateEvent(NULL, TRUE, FALSE, NULL);
    
    if (app_state.data_ready_event == NULL) {
        printf("Error creating event\n");
        return 1;
    }
    
    // Seed random number generator
    srand((unsigned int)time(NULL));
    
    // Set up console handler
    if (!SetConsoleCtrlHandler(console_handler, TRUE)) {
        printf("Error setting console handler\n");
        CloseHandle(app_state.data_ready_event);
        DeleteCriticalSection(&app_state.cs);
        return 1;
    }
    
    // Create threads
    HANDLE threads[3];
    DWORD thread_ids[3];
    
    printf("Creating threads...\n");
    
    threads[0] = CreateThread(NULL, 0, fast_loop_thread, NULL, 0, &thread_ids[0]);
    if (threads[0] == NULL) {
        fprintf(stderr, "Error creating fast loop thread\n");
        CloseHandle(app_state.data_ready_event);
        DeleteCriticalSection(&app_state.cs);
        return 1;
    }
    
    threads[1] = CreateThread(NULL, 0, slow_loop_thread, NULL, 0, &thread_ids[1]);
    if (threads[1] == NULL) {
        fprintf(stderr, "Error creating slow loop thread\n");
        app_state.stop_requested = 1;
        WaitForSingleObject(threads[0], INFINITE);
        CloseHandle(threads[0]);
        CloseHandle(app_state.data_ready_event);
        DeleteCriticalSection(&app_state.cs);
        return 1;
    }
    
    threads[2] = CreateThread(NULL, 0, monitor_thread, NULL, 0, &thread_ids[2]);
    if (threads[2] == NULL) {
        fprintf(stderr, "Error creating monitor thread\n");
        app_state.stop_requested = 1;
        WaitForMultipleObjects(2, threads, TRUE, INFINITE);
        CloseHandle(threads[0]);
        CloseHandle(threads[1]);
        CloseHandle(app_state.data_ready_event);
        DeleteCriticalSection(&app_state.cs);
        return 1;
    }
    
    printf("All threads started successfully!\n");
    printf("System is running...\n");
    
    // Wait for all threads to complete
    WaitForMultipleObjects(3, threads, TRUE, INFINITE);
    
    // Cleanup
    for (int i = 0; i < 3; i++) {
        CloseHandle(threads[i]);
    }
    CloseHandle(app_state.data_ready_event);
    DeleteCriticalSection(&app_state.cs);
    
    printf("System stopped gracefully\n");
    return 0;
}