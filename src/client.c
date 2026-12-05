
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/epoll.h>
#include <unistd.h>
#include <errno.h>

#define SOCKET_PATH "/tmp/chat.sock"
#define BUFFER_SIZE 1024
#define MAX_EVENTS 10

void cleanup(int epoll_fd, int socket_fd)
{
    close(epoll_fd);
    close(socket_fd);
}

int main(int argc, char *argv[])
{
    int socket_fd;
    int epoll_fd;
    struct sockaddr_un name;
    struct epoll_event event;
    struct epoll_event events[MAX_EVENTS];
    char username[BUFFER_SIZE];

    if(argc != 2)
    {
        printf("Usage: %s <username>\n", argv[0]);
        return EXIT_FAILURE;
    }

    socket_fd = socket(AF_UNIX, SOCK_STREAM, 0);

    if(socket_fd == -1)
    {
        perror("socket");
        return EXIT_FAILURE;
    }

    memset(&name, 0, sizeof(name));
    name.sun_family = AF_UNIX;
    strncpy(name.sun_path, SOCKET_PATH, sizeof(name.sun_path) - 1);

    if(connect(socket_fd, (struct sockaddr *)&name, sizeof(name)) == -1)
    {
        perror("connect");
        close(socket_fd);
        return EXIT_FAILURE;
    }

    printf("Connected to chat server\n");

    /* Send username for registration */
    int username_len = snprintf(username, sizeof(username), "%s\n", argv[1]);

    if(write(socket_fd, username, username_len) == -1)
    {
        perror("write username");
        close(socket_fd);
        return EXIT_FAILURE;
    }

    epoll_fd = epoll_create1(0);

    if(epoll_fd == -1)
    {
        perror("epoll_create1");
        close(socket_fd);
        return EXIT_FAILURE;
    }

    /* Register socket and stdin with epoll */
    event.events = EPOLLIN;
    event.data.fd = socket_fd;

    if(epoll_ctl(epoll_fd, EPOLL_CTL_ADD, socket_fd, &event) == -1)
    {
        perror("epoll_ctl socket");
        close(epoll_fd);
        close(socket_fd);
        return EXIT_FAILURE;
    }

    event.events = EPOLLIN;
    event.data.fd = STDIN_FILENO;

    if(epoll_ctl(epoll_fd, EPOLL_CTL_ADD, STDIN_FILENO, &event) == -1)
    {
        perror("epoll_ctl stdin");
        close(epoll_fd);
        close(socket_fd);
        return EXIT_FAILURE;
    }

        /* Event loop */
        while(1)
        {
            int num_events = epoll_wait(epoll_fd, events, MAX_EVENTS, -1);

            if(num_events == -1)
            {
                if(errno == EINTR)
                    continue;

                perror("epoll_wait");
                break;
            }

            for(int i = 0; i < num_events; i++)
            {
                int fd = events[i].data.fd;
                char buffer[BUFFER_SIZE];
                ssize_t bytes_read;

                if(fd == STDIN_FILENO)
                {
                    bytes_read = read(STDIN_FILENO, buffer, sizeof(buffer));

                    if(bytes_read <= 0)
                        break;

                    if((bytes_read == 5 && strncmp(buffer, "/quit", 5) == 0) || 
                        (bytes_read == 6 && strncmp(buffer, "/quit\n", 6) == 0))
                    {
                        cleanup(epoll_fd, socket_fd);
                        return EXIT_SUCCESS;
                    }

                    if(write(socket_fd, buffer, bytes_read) == -1)
                    {
                        perror("write");
                        cleanup(epoll_fd, socket_fd);
                        return EXIT_FAILURE;
                    }
                }
                else if(fd == socket_fd)
                {
                    bytes_read = read(socket_fd, buffer, sizeof(buffer) - 1);

                    if(bytes_read == -1)
                    {
                        perror("read socket");
                        cleanup(epoll_fd, socket_fd);
                        return EXIT_FAILURE;
                    }

                    if(bytes_read == 0)
                    {
                        printf("\nServer disconnected\n");
                        cleanup(epoll_fd, socket_fd);
                        return EXIT_FAILURE;
                    }

                    buffer[bytes_read] = '\0';
                    printf("%s", buffer);
                    fflush(stdout);
                }
            }
        }

    cleanup(epoll_fd, socket_fd);
    return EXIT_SUCCESS;
}
