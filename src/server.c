#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/epoll.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>

#define SOCKET_PATH "/tmp/chat.sock"
#define MAX_CLIENTS 5
#define BACKLOG 30
#define MAX_EVENTS 10
#define BUFFER_SIZE 1024

int server (int client_socket)
{

}

int main (void)
{
    int socket_fd;
    struct sockaddr_un name;
    int epoll_fd;
    struct epoll_event event;
    struct epoll_event events[MAX_EVENTS];
    int clients[MAX_CLIENTS];

    for(int i = 0; i < MAX_CLIENTS; i++)
        clients[i] = -1;

    socket_fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if(socket_fd == -1) 
    {
        perror("socket");
        exit(EXIT_FAILURE);
    }

    unlink(SOCKET_PATH);

    memset(&name, 0, sizeof(name));
    name.sun_family = AF_UNIX;
    strncpy(name.sun_path, SOCKET_PATH, sizeof(name.sun_path) - 1);

    if (bind(socket_fd, (struct sockaddr *)&name, sizeof(name)) == -1) 
    {
        perror("bind");
        close(socket_fd);
        exit(EXIT_FAILURE);
    }

    if (listen(socket_fd, BACKLOG) == -1) 
    {
        perror("listen");
        close(socket_fd);
        unlink(SOCKET_PATH);
        exit(EXIT_FAILURE);
    }

    printf("Chat server listening on %s\n", SOCKET_PATH);


    epoll_fd = epoll_create1(0);

    if(epoll_fd == -1) 
    {
        perror("epoll_create1");
        exit(EXIT_FAILURE);
    }

    /* Register listening socket */
    event.events = EPOLLIN;
    event.data.fd = socket_fd;

    if(epoll_ctl(epoll_fd, EPOLL_CTL_ADD, socket_fd, &event) == -1) 
    {
        perror("epoll_ctl");
        exit(EXIT_FAILURE);
    }

    /* Main event loop */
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

            if(fd == socket_fd)
            {
                int client_fd;
                int i;

                client_fd = accept(socket_fd, NULL, NULL);

                if(client_fd == -1)
                {
                    perror("accept");
                    continue;
                }

                /* Find an available slot */
                for(i = 0; i < MAX_CLIENTS; i++)
                    if(clients[i] == -1)
                        break;

                if(i == MAX_CLIENTS)
                {
                    printf("Maximum number of clients reached\n");
                    close(client_fd);
                    continue;
                }

                clients[i] = client_fd;

                /* Register client socket with epoll */
                event.events = EPOLLIN;
                event.data.fd = client_fd;

                if(epoll_ctl(epoll_fd, EPOLL_CTL_ADD, client_fd, &event) == -1)
                {
                    perror("epoll_ctl client");
                    close(client_fd);
                    clients[i] = -1;
                    continue;
                }

                printf("New client connected: fd=%d\n", client_fd);
            }
            else 
            {
                char buffer[BUFFER_SIZE];
                ssize_t bytes_read;

                bytes_read = read(fd, buffer, sizeof(buffer) - 1);

                if(bytes_read == -1)
                {
                    perror("read");
                }
                else if(bytes_read == 0)
                {
                    printf("Client disconnected: fd=%d\n", fd);

                    epoll_ctl(epoll_fd, EPOLL_CTL_DEL, fd, NULL);
                    close(fd);

                    for(int j = 0; j < MAX_CLIENTS; j++)
                    {
                        if(clients[j] == fd)
                        {
                            clients[j] = -1;
                            break;
                        }
                    }
                }
                else
                {
                    buffer[bytes_read] = '\0';
                    printf("Client %d: %s", fd, buffer);
                }
            }
        }
    }

    close(socket_fd);
    unlink(SOCKET_PATH);

    return 0;

}