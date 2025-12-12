#include <stdbool.h>
#include <stdio.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <string.h>
#include <errno.h>
#include <stdlib.h>
#include <unistd.h>
#include <time.h>
#include <pthread.h>
#include <signal.h>
#include <ctype.h>
#include <stdint.h>

typedef enum MessageType {
    LOGIN,
    LOGOUT,
    MESSAGE_SEND,
    MESSAGE_RECV = 10,
    DISCONNECT = 12,
    SYSTEM
} message_type_t;

typedef struct __attribute__((packed)) Message { 
    uint32_t type;
    uint32_t timestamp;
    char username[32];
    char message[1024];
} message_t;


typedef struct Settings {
    struct sockaddr_in server;
    bool quiet;
    int socket_fd;
    bool running;
    char username[32];
} settings_t;

static char* COLOR_RED = "\033[31m";
static char* COLOR_GRAY = "\033[90m";
static char* COLOR_RESET = "\033[0m";
static settings_t settings = {0};
// Flag to indiciate if client has been stopped suddenly
static int stop_flag = 0;

// Forward declarations so functions can be defined in any order
ssize_t perform_full_write(int fd, const void *buf, size_t n);
ssize_t perform_full_read(int fd, void *buf, size_t n);

// Helper function to print "--help" message
void print_help(void){
    printf(
        "usage: ./client [-h] [--port PORT] [--ip IP] [--domain DOMAIN] [--quiet]\n"
        "\n"
        "mycord client\n"
        "\n"
        "options:\n"
        "  --help                show this help message and exit\n"
        "  --port PORT           port to connect to (default: 8080)\n"
        "  --ip IP               IP to connect to (default: \"127.0.0.1\")\n"
        "  --domain DOMAIN       Domain name to connect to (if domain is specified, IP must not be)\n"
        "  --quiet               do not perform alerts or mention highlighting\n"
        "\n"
        "examples:\n"
        "  ./client --help (prints the above message)\n"
        "  ./client --port 1738 (connects to a mycord server at 127.0.0.1:1738)\n"
        "  ./client --domain example.com (connects to a mycord server at example.com:8080)\n"
    );
}

// Parse and verify command line arguments, returns 0 on success, -1 on failure
int process_args(int argc, char *argv[]) {
    // Set default values for server
    settings.server.sin_family = AF_INET; //ipv4 connection
    settings.server.sin_port = htons(8080); // default port 8080
    inet_pton(AF_INET, "127.0.0.1", &settings.server.sin_addr); // default IP
    settings.socket_fd = -1; // default socket fd
    settings.quiet = false; // default quiet mode off
    // Toggles
    int ip_on = 0;
    int domain_on = 0;

    // Loop through arguments
    for(int i = 1; i < argc; i++) {
        if(strcmp(argv[i], "--help") == 0){ // Check for --help flag
            // Print help message and return 0 for success
            print_help(); 
            return 1;
        } else if (strcmp(argv[i], "--port") == 0) { // Check for --port flag
            // Check for next argument
            if(i+1 >= argc){
                fprintf(stderr, "Error: --port requires an argument\n");
                return -1;
            }
            // Declare port variable here
            int port = atoi(argv[++i]);
            // Check for valid port number
            if (port <= 0 || port > 65535) {
                // If out of range (1, 65535), print error and return -1 for failure
                fprintf(stderr, "Error: Invalid port number: %s\n", argv[i]);
                return -1;
            }
            // Set port in settings structure
            settings.server.sin_port = htons(port);
        } else if (strcmp(argv[i], "--ip") == 0) { // Check for --ip flag
            // Check for next argument
            if(i+1 >= argc){
                fprintf(stderr, "Error: --ip requires an argument\n");
                return -1;
            }
            // If domain was already specified, print error and return -1 for failure
            if(domain_on) {
                fprintf(stderr, "Error: Cannot specify both --ip and --domain\n");
                return -1;
            }

            // Call inet_pton to convert IP address string to binary form and check for validity
            if(inet_pton(AF_INET, argv[++i], &settings.server.sin_addr) != 1) {
                // If invalid IP address, print error and return -1 for failure
                fprintf(stderr, "Error: Invalid IP address - %s\n", argv[i]);
                return -1;
            }
            // Set ip toggle on, because --ip was specified
            ip_on = 1;
        } else if (strcmp(argv[i], "--domain") == 0) { // Check for --domain flag 
            // Check for next argument
            if(i+1 >= argc){
                fprintf(stderr, "Error: --domain requires an argument\n");
                return -1;
            }
            // If IP was already specified, print error and return -1 for failure
            if(ip_on) {
                fprintf(stderr, "Error: Cannot specify both --ip and --domain\n");
                return -1;
            }
            // Resolve ip address using gethostbyname
            struct hostent *he = gethostbyname(argv[++i]);
            // Check if gethostbyname failed
            if(he == NULL || he->h_addr_list[0] == NULL || he->h_addr_list == NULL) {
                fprintf(stderr, "Error: Failed to resolve domain name - %s\n", argv[i]);
                return -1;
            }
            // Copy the first resolved IP address into settings struct
            memcpy(&settings.server.sin_addr, he->h_addr_list[0], he->h_length);
            // Set domain toggle on, because --domain was specified
            domain_on = 1;
        } else if (strcmp(argv[i], "--quiet") == 0) { // Check for --quiet flag
            settings.quiet = true;
        } else { // Unknown argument
            fprintf(stderr, "Error: Unknown argument - %s\n", argv[i]);
            return -1;
        }
    }

    // All arguments processed successfully
    return 0;
}

// Get username from whoami command, returns 0 on success, -1 on failure 
int get_username() {
    // Declare buffer
    char buffer[64] = {0};
    // Declare pointer to whoami command
    FILE *fp = popen("whoami", "r");
    // Check if popen failed
    if(!fp) {
        fprintf(stderr, "Error: Failed to run whoami command\n");
        return -1;
    }
    // Read output of whoami command
    if(!fgets(buffer, sizeof(buffer), fp)) {
        // If fgets failed, print error, close stream, and return -1 for failure
        fprintf(stderr, "Error: Failed to read whoami output\n");
        pclose(fp);
        fp = NULL;
        return -1;
    }
    // Close stream
    pclose(fp);
    fp = NULL;
    // Remove newline character from username and null-terminates
    buffer[strcspn(buffer, "\r\n")] = '\0';
    // Check if username is empty
    size_t len = strlen(buffer);
    if(len == 0) {
        fprintf(stderr, "Error: Username cannot be empty\n");
        return -1;
    }
    // Validate if username contains only ASCII/alphanumeric characters
    for(size_t i = 0; i < len; i++) {
        if(!isprint((unsigned char)buffer[i]) || !isalnum((unsigned char)buffer[i])) {
            fprintf(stderr, "Error: Username contains invalid characters\n");
            return -1;
        }
    }

    // Copy username to settings struct
    strncpy(settings.username, buffer, sizeof(settings.username) - 1);
    // Return success
    return 0;
}

// Signal handler to gracefully handle termination signals
void handle_signal(int signal) {
    // Set stop_flag to indicate sudden stop
    stop_flag = 1;
    // Set running flag to false to stop threads
    settings.running = false;
}

// Helper the guarantees full read of n bytes, returns number of bytes read or -1 on error
ssize_t perform_full_read(int fd, void *buf, size_t n) {
    // Declare pointer to buffer and total read counter
    char *ptr = buf;
    size_t total_read = 0;
    // Loop until all bytes are read
    while(total_read < n) {
        ssize_t bytes_read = read(fd, ptr + total_read, n - total_read);
        if(bytes_read < 0) {
            if(errno == EINTR) continue; // Interrupted
            return -1; // Actual error
        }
        // If no progress made, return -1 for failure
        if(bytes_read == 0) return -1;  
        // Add to total read
        total_read += bytes_read;
    }
    // Return number of bytes read
    return (ssize_t)total_read;
}

void* receive_messages_thread(void* arg) {
    // Declare message variable
    message_t msg;
    // Loop while running flag is true
    while(settings.running) {
        // read message from the server (ensure no short reads)
        if(perform_full_read(settings.socket_fd, &msg, sizeof(msg)) != sizeof(msg)) {
            // If error has occured, stop messages running and break from loop
            settings.running = false;
            break;
        }
        // check the message type
        uint32_t msg_type = ntohl(msg.type);
        uint32_t msg_timestamp = ntohl(msg.timestamp);
        // for message types, print the message and do highlight parsing (if not quiet)
        if(msg_type == MESSAGE_RECV) {
            // Declare buffer for timestamp and format it
            char tbuffer[32];
            time_t t = (time_t)msg_timestamp;
            strftime(tbuffer, sizeof(tbuffer), "%Y-%m-%d %H:%M:%S", localtime(&t));

            char output_message[2048]; // buffer for final output message

            // Do highlight parsing if not in quiet mode
            if(!settings.quiet) {
                // Obtain username, message ptr, and destination ptr
                const char *username_ptr = settings.username;
                size_t username_len = strlen(username_ptr);
                const char *src = msg.message;
                char *dst = output_message;
                // Variable to track how much space is left in output buffer to prevent overflow
                size_t length_left = sizeof(output_message) - 1; 
                // Loop through source message and look for mention occurences
                while(*src && length_left > 0) {
                    // Use strstr() to find next occurrence of username in message
                    const char *mention_pos = strstr(src, username_ptr);
                    // Check if mention was found and an @ proceeds it (checks to make sure there is a character before username)
                    if(mention_pos && mention_pos > msg.message && *(mention_pos -1) == '@'){
                        // Calculates how many cahracters are between current src and mention position
                        size_t space = (size_t)(mention_pos-src -1); // -1 to account for @
                        // Ensure more than remaining capcity is not copied
                        if(space > length_left) space = length_left;
                        // Copy non-mention part to output buffer
                        memcpy(dst, src, space);
                        // Advance output pointer and decrements remaining length
                        dst += space;
                        length_left -= space;

                        // Create bell and color codes for mention
                        int n = snprintf(dst, length_left, "\a%s@%s%s", COLOR_RED, username_ptr, COLOR_RESET);
                        // Quick check for snprintf errors or overflow
                        if (n < 0 || (size_t)n >= length_left) {
                            length_left = 0;
                            break;
                        }

                        // Advance output pointer and decrements remaining length
                        dst += n;
                        length_left -= n;

                        // Change src pointer to after the mention
                        src = mention_pos + username_len;
                    } else{
                        // No more mentions found, copy char and continue
                        *dst++ = *src++;
                        length_left--;  
                    }
                }
                // Null-terminate output buffer
                *dst = '\0';
                    
                } else{
                    // Otherwise, no highlight parsing, copy message directly
                    strncpy(output_message, msg.message, sizeof(output_message) - 1);
                    output_message[sizeof(output_message) - 1] = '\0'; // ensure null-termination
                }   
                // Print final formatted message
                printf("[%s] %s: %s\n", tbuffer, msg.username, output_message);
                // Flush stdout and break out of conditional 
                fflush(stdout);
            } 
            // for system types, print the message in gray with username SYSTEM
            else if (msg_type == SYSTEM) {
                printf("%s[SYSTEM] %s%s\n", COLOR_GRAY, msg.message, COLOR_RESET);
                // Flush stdout and break out of conditional 
                fflush(stdout);
            }
            // for disconnect types, print the reason in red with username DISCONNECT and exit
            else if(msg_type == DISCONNECT) {
                printf("%s[DISCONNECT] %s%s\n", COLOR_RED, msg.message, COLOR_RESET);
                // Flush stdout, stop running messages, and break out of conditional
                fflush(stdout);
                settings.running = false; 
                break;
            }
            // for anything else, print an error
            else{
                fprintf(stderr, "Error: Unknown message type: %u\n", msg_type);
                fflush(stderr);
                break;
            }
        }
    return NULL;
}

// Helper that guanrantees full write of n bytes, returns number of bytes written or -1 on error
ssize_t perform_full_write(int fd, const void *buf, size_t n) {
    // Declare pointer to buffer and total written counter
    const char *ptr = buf;
    size_t total_written = 0;
    // Loop until all bytes are written
    while(total_written < n) {
        ssize_t bytes_written = write(fd, ptr + total_written, n - total_written);
        if(bytes_written < 0) {
            if(errno == EINTR) continue; // Interrupted
            return -1; // Actual error
        }
        // If no progress made, return -1 for failure
        if(bytes_written == 0) return -1;

        // Add to total written
        total_written += bytes_written;
    }
    // Return number of bytes written
    return (ssize_t)total_written;
}

int main(int argc, char *argv[]) {
    // setup sigactions (ill-advised to use signal for this project, use sigaction with default (0) flags instead)
    // Create sigaction struct
    struct sigaction sa = {0};
    sa.sa_handler = handle_signal; // Set handler function
    sigemptyset(&sa.sa_mask); // Initialize signal set to empty
    sa.sa_flags = 0; // Specify no special flags
    // Set up handlers for SIGINT and SIGTERM
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);


    // Parse arguments
    int arg_result = process_args(argc, argv);
    if(arg_result == 1) return 0; // help message printed
    if(arg_result == -1) return 1; // error parsing arguments

    // Get username
    if(get_username() != 0) {
        return 1; // error getting username
    }

    // Create socket
    settings.socket_fd = socket(AF_INET, SOCK_STREAM, 0);

    // Check for socket creation error
    if(settings.socket_fd < 0) {
        fprintf(stderr, "Error: Failed to create socket: %s\n", strerror(errno));
        return 1;
    }
    // Connect to server
    if(connect(settings.socket_fd, (struct sockaddr*)&settings.server, sizeof(settings.server)) < 0) {
        // Error connecting to server
        fprintf(stderr, "Error: Failed to connect to server: %s\n", strerror(errno));
        close(settings.socket_fd);
        settings.socket_fd = -1;
        return 1;
    }

    // create and send login message
    message_t login_msg = {0};
    login_msg.type = htonl(LOGIN);
    // Set username
    strncpy(login_msg.username, settings.username, sizeof(login_msg.username) - 1);
    // Preform full write of login message and check for errors
    if(perform_full_write(settings.socket_fd, &login_msg, sizeof(login_msg)) != sizeof(login_msg)) {
        // If error has occured, print error message, close socket, and return 1
        fprintf(stderr, "Error: Failed to send login message: %s\n", strerror(errno));
        close(settings.socket_fd);
        settings.socket_fd = -1;
        return 1;
    }

    // create and start receive messages thread
    settings.running = true; // set running flag to true to let threads run
    pthread_t recv_thread;
    // Create thread and check for errors
    if(pthread_create(&recv_thread, NULL, receive_messages_thread, NULL) != 0){
        fprintf(stderr, "Error: Failed to create receive messages thread: %s\n", strerror(errno));
        close(settings.socket_fd);
        settings.socket_fd = -1;
        return 1;
    }

    // Declare buffer and current size
    char *line_buf = NULL;
    size_t line_buf_size = 0;

    // Main loop to read from STDIN and send messages to server
    while(settings.running) {
        // Read line from STDIN
        ssize_t nread = getline(&line_buf, &line_buf_size, stdin);
        // Check for errors or EOF
        if(nread < 0) {
            // If error occured, check if its EOF
            if(feof(stdin)) {
                // On EOF (which is CTRL + D) send a logut message
                message_t logout_msg = {0};
                logout_msg.type = htonl(LOGOUT);
                perform_full_write(settings.socket_fd, &logout_msg, sizeof(logout_msg));
            }
            // Stop running and break from loop
            settings.running = false;
            break;
        }

        // Remove newline and carriage character from input
        line_buf[strcspn(line_buf, "\r\n")] = '\0';
        size_t len = strlen(line_buf); // Length of input line

        // Validate length (1-1023 characters)
        if(len == 0 || len > 1023) {    
            fprintf(stderr, "Error: Invalid message length \n");
            continue; // Skip sending this message
        }

        // Validate printable ASCII characters only
        bool contains_nonprintable = false;
        for(int i = 0; i < len; i++) {
            if(!isprint((unsigned char)line_buf[i])) {
                contains_nonprintable = true;
                break;
            }
        }
        if(contains_nonprintable) {
            fprintf(stderr, "Error: Message contains non-printable characters\n");
            continue; 
        }

        // Create message struct and fill with text and type of message
        message_t output_msg = {0};
        output_msg.type = htonl(MESSAGE_SEND);
        strncpy(output_msg.message, line_buf, sizeof(output_msg.message) - 1);
        // Send message to server and check for errors
        if(perform_full_write(settings.socket_fd, &output_msg, sizeof(output_msg)) != sizeof(output_msg)) {
            fprintf(stderr, "Error: Failed to send message: %s\n", strerror(errno));
            settings.running = false;
            break; 
        }
    }
    // Check for stop_flag to indicate sudden stop (outside of signal handler to make async-signal safe)
    if(stop_flag && settings.socket_fd >= 0) {
        // Create logout message
        message_t logout_msg = {0};
        logout_msg.type = htonl(LOGOUT);
        // Send logout message to server
        perform_full_write(settings.socket_fd, &logout_msg, sizeof(logout_msg));
    }

    // Free line buffer, if allocated
    if(line_buf) {
        free(line_buf);
        line_buf = NULL;
    }    
    // wait for the thread / clean up
    pthread_join(recv_thread, NULL);
    if(settings.socket_fd >= 0) {
        close(settings.socket_fd);
        settings.socket_fd = -1;
    }

    // cleanup and return
    return 0;
}
