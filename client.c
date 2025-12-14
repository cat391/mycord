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
#include <termios.h>
#include <sys/ioctl.h>

typedef enum MessageType {
    LOGIN,
    LOGOUT,
    MESSAGE_SEND,
    MESSAGE_RECV = 10,
    DISCONNECT = 12,
    SYSTEM = 13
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
    bool tui;
    int socket_fd;
    bool running;
    char username[32];
} settings_t;

// Color codes for message rendering and TUI accents
static const char* COLOR_RED = "\033[31m";
static const char* COLOR_GRAY = "\033[90m";
static const char* COLOR_BOLD = "\033[1m";
static const char* COLOR_BLUE = "\033[34m";
static const char* COLOR_LIGHT_BLUE = "\033[94m";
static const char* COLOR_RESET = "\033[0m";

// Box drawing glyphs for the TUI input
static const char* BOX_TL = "┌";
static const char* BOX_TR = "┐";
static const char* BOX_BL = "└";
static const char* BOX_BR = "┘";
static const char* BOX_H = "─";
static const char* BOX_V = "│";

static settings_t settings = {0};
static bool tui_enabled = false; // Toggle for --tui mode
static bool tui_active = false; // True when terminal is in alt buffer/raw mode
static int tui_scroll_offset = 0; // How far back we are scrolled
static char tui_input[1024] = {0}; // Input buffer for TUI mode
static size_t tui_input_len = 0; // Current length of TUI input
static struct termios tui_orig_termios; // Saved terminal settings

typedef struct {
    char **lines;
    size_t count;
    size_t cap;
} tui_log_t;
static tui_log_t tui_log = {0}; // Log of rendered lines for TUI
static pthread_mutex_t tui_lock = PTHREAD_MUTEX_INITIALIZER;
// Flag to indicate if client has been stopped suddenly; set by signal handler
static volatile sig_atomic_t stop_flag = 0;

// Forward declarations so functions can be defined in any order
ssize_t perform_full_write(int fd, const void *buf, size_t n);
ssize_t perform_full_read(int fd, void *buf, size_t n);
void tui_redraw(void);

// Helper function to print "--help" message
void print_help(void){
    printf(
        "usage: ./client [-h] [--port PORT] [--ip IP] [--domain DOMAIN] [--quiet] [--tui]\n"
        "\n"
        "mycord client\n"
        "\n"
        "options:\n"
        "  --help                show this help message and exit\n"
        "  --port PORT           port to connect to (default: 8080)\n"
        "  --ip IP               IP to connect to (default: \"127.0.0.1\")\n"
        "  --domain DOMAIN       Domain name to connect to (if domain is specified, IP must not be)\n"
        "  --quiet               do not perform alerts or mention highlighting\n"
        "  --tui                 enable text UI mode (input at bottom, scrollable messages)\n"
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
    settings.tui = false; // default TUI mode off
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
            // Check if gethostbyname failed or returned no IPv4 results
            if(he == NULL || he->h_addr_list == NULL || he->h_addr_list[0] == NULL) {
                fprintf(stderr, "Error: Failed to resolve domain name - %s\n", argv[i]);
                return -1;
            }
            // Copy the first resolved IP address into settings struct
            memcpy(&settings.server.sin_addr, he->h_addr_list[0], he->h_length);
            // Set domain toggle on, because --domain was specified
            domain_on = 1;
        } else if (strcmp(argv[i], "--quiet") == 0) { // Check for --quiet flag
            settings.quiet = true;
        } else if (strcmp(argv[i], "--tui") == 0) {
            settings.tui = true;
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

// Duplicate helper for TUI log
static char* tui_strdup(const char *s) {
    if(!s) return NULL;
    size_t len = strlen(s);
    char *copy = malloc(len + 1);
    if(copy) memcpy(copy, s, len + 1);
    return copy;
}

static void tui_log_append(const char *line) {
    if(!tui_enabled) return;
    // Append a new rendered line to the scrollback buffer
    pthread_mutex_lock(&tui_lock);
    if(tui_log.count + 1 > tui_log.cap) {
        size_t new_cap = tui_log.cap ? tui_log.cap * 2 : 64;
        char **new_lines = realloc(tui_log.lines, new_cap * sizeof(char*));
        if(!new_lines) {
            pthread_mutex_unlock(&tui_lock);
            return;
        }
        tui_log.lines = new_lines;
        tui_log.cap = new_cap;
    }
    tui_log.lines[tui_log.count] = tui_strdup(line ? line : "");
    tui_log.count++;
    pthread_mutex_unlock(&tui_lock);
    tui_redraw();
}

static void tui_clamp_scroll(size_t visible_rows) {
    // Limit scroll offset to available history
    size_t max_scroll = 0;
    if(tui_log.count > visible_rows) {
        max_scroll = tui_log.count - visible_rows;
    }
    if(tui_scroll_offset > (int)max_scroll) {
        tui_scroll_offset = (int)max_scroll;
    }
}

void tui_redraw(void) {
    if(!tui_enabled || !tui_active) return;
    pthread_mutex_lock(&tui_lock);
    // Grab terminal size for layout
    struct winsize ws = {0};
    int rows = 24;
    int cols = 80;
    if(ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_row > 0 && ws.ws_col > 0) {
        rows = ws.ws_row;
        cols = ws.ws_col;
    }
    size_t message_rows = rows > 2 ? (size_t)(rows - 2) : 0;
    tui_clamp_scroll(message_rows);
    size_t start = 0;
    if(tui_log.count > message_rows) {
        size_t offset = (size_t)tui_scroll_offset;
        if(offset > tui_log.count - message_rows) offset = tui_log.count - message_rows;
        start = tui_log.count - message_rows - offset;
    }
    size_t end = tui_log.count;
    if(message_rows < end - start) {
        end = start + message_rows;
    }
    printf("\033[2J\033[H"); // clear screen and move cursor home
    for(size_t i = start; i < end; i++) {
        fwrite(tui_log.lines[i], 1, strlen(tui_log.lines[i]), stdout);
        if(i + 1 < end) putchar('\n');
    }
    // Draw input box top border
    printf("\033[%d;1H", rows - 1);
    if(cols >= 2) {
        fputs(BOX_TL, stdout);
        for(int i = 0; i < cols - 2; i++) fputs(BOX_H, stdout);
        fputs(BOX_TR, stdout);
    } else {
        fputs(BOX_TL, stdout);
    }
    // Draw input line with box and prompt
    printf("\033[%d;1H", rows);
    size_t inner_width = cols >= 2 ? (size_t)(cols - 2) : 0;
    size_t prompt_len = 2; // "> "
    size_t max_display = inner_width > prompt_len ? inner_width - prompt_len : 0;
    size_t display_len = tui_input_len;
    const char *display_ptr = tui_input;
    if(max_display && display_len > max_display) {
        display_ptr = tui_input + (display_len - max_display);
        display_len = max_display;
    }
    if(cols >= 2) {
        fputs(BOX_V, stdout);
        size_t written = 0;
        if(inner_width >= 1) {
            // Color prompt glyph in blue
            fputs(COLOR_BLUE, stdout);
            putchar('>');
            written++;
        }
        if(inner_width >= 2) {
            putchar(' ');
            written++;
        }
        size_t room = inner_width > written ? inner_width - written : 0;
        if(room > 0 && display_len > room) display_len = room;
        fwrite(display_ptr, 1, display_len, stdout);
        written += display_len;
        for(size_t i = written; i < inner_width; i++) putchar(' ');
        fputs(BOX_V, stdout);
    } else {
        // Color prompt glyph in blue
        fputs(COLOR_BLUE, stdout);
        putchar('>');
        putchar(' ');
        fwrite(display_ptr, 1, display_len, stdout);
    }
    fputs(COLOR_RESET, stdout);
    // Ensure cursor at end of input
    size_t col = 2 + prompt_len + display_len;
    if(col > (size_t)cols) col = cols;
    printf("\033[%d;%luH", rows, (unsigned long)col);
    fflush(stdout);
    pthread_mutex_unlock(&tui_lock);
}

static bool tui_init(void) {
    if(!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) {
        fprintf(stderr, "Error: --tui requires a TTY\n");
        return false;
    }
    if(tcgetattr(STDIN_FILENO, &tui_orig_termios) != 0) {
        fprintf(stderr, "Error: Failed to get terminal attributes: %s\n", strerror(errno));
        return false;
    }
    // Switch terminal to raw mode so we can capture keys directly
    struct termios raw = tui_orig_termios;
    raw.c_lflag &= ~(ICANON | ECHO);
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    if(tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw) != 0) {
        fprintf(stderr, "Error: Failed to set terminal to raw mode: %s\n", strerror(errno));
        return false;
    }
    printf("\033[?1049h"); // alternate screen buffer
    printf("\033[2J\033[H");
    tui_active = true;
    tui_redraw();
    return true;
}

static void tui_cleanup(void) {
    if(tui_active) {
        printf("\033[?1049l"); // leave alternate screen
        printf("\033[?25h");   // ensure cursor visible
        fflush(stdout);
        tcsetattr(STDIN_FILENO, TCSAFLUSH, &tui_orig_termios);
        tui_active = false;
    }
    // Free scrollback lines
    pthread_mutex_lock(&tui_lock);
    for(size_t i = 0; i < tui_log.count; i++) {
        free(tui_log.lines[i]);
    }
    free(tui_log.lines);
    tui_log.lines = NULL;
    tui_log.count = tui_log.cap = 0;
    pthread_mutex_unlock(&tui_lock);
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
        // ensure buffers are null-terminated in case the server sent edge values
        msg.username[sizeof(msg.username) - 1] = '\0';
        msg.message[sizeof(msg.message) - 1] = '\0';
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
                const char *username_ptr = settings.username;
                size_t username_len = strlen(username_ptr);
                const char *src = msg.message;
                char *dst = output_message;
                size_t length_left = sizeof(output_message) - 1;
                while(*src && length_left > 0) {
                    if(*src == '@' && username_len > 0 && strncmp(src + 1, username_ptr, username_len) == 0) {
                        int n = snprintf(dst, length_left + 1, "\a%s@%s%s", COLOR_RED, username_ptr, COLOR_RESET);
                        if(n < 0 || (size_t)n > length_left) {
                            length_left = 0;
                            break;
                        }
                        dst += n;
                        src += username_len + 1; // skip '@' + username
                        length_left -= (size_t)n;
                    } else {
                        *dst++ = *src++;
                        length_left--;
                    }
                }
                *dst = '\0';
            } else {
                // Otherwise, no highlight parsing, copy message directly
                strncpy(output_message, msg.message, sizeof(output_message) - 1);
                output_message[sizeof(output_message) - 1] = '\0'; // ensure null-termination
            }
            char line[2304];

            // Use light-blue bold usernames in TUI, plain in normal mode
            if(tui_enabled) {
                snprintf(line, sizeof(line), "[%s] %s%s%s%s%s: %s", tbuffer, COLOR_BOLD, COLOR_LIGHT_BLUE, msg.username, COLOR_RESET, COLOR_RESET, output_message);
            } else {
                snprintf(line, sizeof(line), "[%s] %s: %s", tbuffer, msg.username, output_message);
            }
            if(tui_enabled) {
                tui_log_append(line);
            } else {
                printf("%s\n", line);
                fflush(stdout);
            }
        } 
        // for system types, print the message in gray with username SYSTEM
        else if (msg_type == SYSTEM) {
            if(tui_enabled) {
                char line[1200];
                snprintf(line, sizeof(line), "%s[SYSTEM] %s%s", COLOR_GRAY, msg.message, COLOR_RESET);
                tui_log_append(line);
            } else {
                printf("%s[SYSTEM] %s%s\n", COLOR_GRAY, msg.message, COLOR_RESET);
                // Flush stdout and break out of conditional 
                fflush(stdout);
            }
        }
        // for disconnect types, print the reason in red with username DISCONNECT and exit
        else if(msg_type == DISCONNECT) {
            if(tui_enabled) {
                char line[1200];
                snprintf(line, sizeof(line), "%s[DISCONNECT] %s%s", COLOR_RED, msg.message, COLOR_RESET);
                tui_log_append(line);
            } else {
                printf("%s[DISCONNECT] %s%s\n", COLOR_RED, msg.message, COLOR_RESET);
                // Flush stdout, stop running messages, and break out of conditional
                fflush(stdout);
            }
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
    int retcode = 0;               // track exit status
    bool recv_started = false;     // track if receive thread was created
    pthread_t recv_thread;
    char *line_buf = NULL;         // getline buffer
    size_t line_buf_size = 0;      // current getline buffer size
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
    if(arg_result == 1) goto cleanup; // help message printed
    if(arg_result == -1) { retcode = 1; goto cleanup; } // error parsing arguments
    tui_enabled = settings.tui;

    // Get username
    if(get_username() != 0) {
        retcode = 1;
        goto cleanup; // error getting username
    }

    // Create socket
    settings.socket_fd = socket(AF_INET, SOCK_STREAM, 0);

    // Check for socket creation error
    if(settings.socket_fd < 0) {
        fprintf(stderr, "Error: Failed to create socket: %s\n", strerror(errno));
        retcode = 1;
        goto cleanup;
    }
    // Connect to server
    if(connect(settings.socket_fd, (struct sockaddr*)&settings.server, sizeof(settings.server)) < 0) {
        // Error connecting to server
        fprintf(stderr, "Error: Failed to connect to server: %s\n", strerror(errno));
        close(settings.socket_fd);
        settings.socket_fd = -1;
        retcode = 1;
        goto cleanup;
    }
    // initialize TUI if requested
    if(tui_enabled) {
        if(!tui_init()) {
            retcode = 1;
            goto cleanup;
        }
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
        retcode = 1;
        goto cleanup;
    }

    // create and start receive messages thread
    settings.running = true; // set running flag to true to let threads run
    // Create thread and check for errors
    if(pthread_create(&recv_thread, NULL, receive_messages_thread, NULL) != 0){
        fprintf(stderr, "Error: Failed to create receive messages thread: %s\n", strerror(errno));
        close(settings.socket_fd);
        settings.socket_fd = -1;
        retcode = 1;
        goto cleanup;
    }
    recv_started = true;

    // Main loop to read from STDIN and send messages to server
    while(settings.running) {
        if(!tui_enabled) {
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
            // Stop processing if a disconnect or other stop was requested while waiting for input
            if(!settings.running) {
                break;
            }

            // Remove newline and carriage character from input
            line_buf[strcspn(line_buf, "\r\n")] = '\0';
            size_t len = strlen(line_buf); // Length of input line

            // Validate length (1-1023 characters)
            if(len == 0 || len > 1023) {    
                fprintf(stderr, "Error: Invalid message length\n");
                continue; // Skip sending this message
            }

            // Validate printable ASCII characters only
            bool contains_nonprintable = false;
            for(size_t i = 0; i < len; i++) {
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
            // If the server already asked us to stop, do not send anything further
            if(!settings.running) {
                break;
            }
            // Send message to server and check for errors
            if(perform_full_write(settings.socket_fd, &output_msg, sizeof(output_msg)) != sizeof(output_msg)) {
                fprintf(stderr, "Error: Failed to send message: %s\n", strerror(errno));
                settings.running = false;
                retcode = 1;
                break; 
            }
        } else {
            // Handle keypresses one byte at a time in raw mode
            char ch = 0;
            ssize_t r = read(STDIN_FILENO, &ch, 1);
            if(r <= 0) {
                settings.running = false;
                break;
            }
            if(ch == 4) { // Ctrl+D
                message_t logout_msg = {0};
                logout_msg.type = htonl(LOGOUT);
                perform_full_write(settings.socket_fd, &logout_msg, sizeof(logout_msg));
                settings.running = false;
                break;
            }
            if(ch == '\r' || ch == '\n') {
                tui_input[tui_input_len] = '\0';
                size_t len = tui_input_len;
                if(len == 0 || len > 1023) {
                    fprintf(stderr, "Error: Invalid message length\n");
                    tui_input_len = 0;
                    tui_input[0] = '\0';
                    tui_redraw();
                    continue;
                }
                bool contains_nonprintable = false;
                for(size_t i = 0; i < len; i++) {
                    if(!isprint((unsigned char)tui_input[i])) {
                        contains_nonprintable = true;
                        break;
                    }
                }
                if(contains_nonprintable) {
                    fprintf(stderr, "Error: Message contains non-printable characters\n");
                    tui_input_len = 0;
                    tui_input[0] = '\0';
                    tui_redraw();
                    continue;
                }
                message_t output_msg = {0};
                output_msg.type = htonl(MESSAGE_SEND);
                strncpy(output_msg.message, tui_input, sizeof(output_msg.message) - 1);
                if(!settings.running) break;
                if(perform_full_write(settings.socket_fd, &output_msg, sizeof(output_msg)) != sizeof(output_msg)) {
                    fprintf(stderr, "Error: Failed to send message: %s\n", strerror(errno));
                    settings.running = false;
                    retcode = 1;
                    break;
                }
                tui_input_len = 0;
                tui_input[0] = '\0';
                tui_scroll_offset = 0;
                tui_redraw();
                continue;
            }
            if(ch == 27) { // Escape sequence
                char seq[2] = {0};
                if(read(STDIN_FILENO, seq, 2) == 2 && seq[0] == '[') {
                    if(seq[1] == 'A') { // up
                        tui_scroll_offset++;
                    } else if(seq[1] == 'B') { // down
                        if(tui_scroll_offset > 0) tui_scroll_offset--;
                    }
                    tui_redraw();
                    continue;
                }
            }
            if(ch == 127 || ch == 8) { // backspace
                if(tui_input_len > 0) {
                    tui_input_len--;
                    tui_input[tui_input_len] = '\0';
                }
                tui_redraw();
                continue;
            }
            if(isprint((unsigned char)ch)) {
                if(tui_input_len < sizeof(tui_input) - 1) {
                    tui_input[tui_input_len++] = ch;
                    tui_input[tui_input_len] = '\0';
                }
                tui_redraw();
            }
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

cleanup:
    if(line_buf) {
        free(line_buf);
        line_buf = NULL;
    }
    if(settings.socket_fd >= 0) {
        close(settings.socket_fd);
        settings.socket_fd = -1;
    }
    if(recv_started) {
        pthread_join(recv_thread, NULL);
    }
    if(tui_enabled) {
        tui_cleanup();
    }
    return retcode;
}
