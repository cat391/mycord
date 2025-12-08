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
            if(he == NULL) {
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

void handle_signal(int signal) {
    return;
}

ssize_t perform_full_read(void *buf, size_t n) {
    return -1;
}

void* receive_messages_thread(void* arg) {
    // while some condition(s) are true
        // read message from the server (ensure no short reads)
        // check the message type
            // for message types, print the message and do highlight parsing (if not quiet)
            // for system types, print the message in gray with username SYSTEM
            // for disconnect types, print the reason in red with username DISCONNECT and exit
            // for anything else, print an error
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
        fprintf(stderr, "Error: Failed to send login message: %s\n", strerror(errno));
        close(settings.socket_fd);
        settings.socket_fd = -1;
        return 1;
    }

    // create and start receive messages thread

    // while some condition(s) are true
        // read a line from STDIN
        // do some error checking (handle EOF, EINTR, etc.)
        // send message to the server
    
    // wait for the thread / clean up

    // cleanup and return
    return 0;
}
