if rawget(getgenv(), "__aurion_remote_spy_watcher") == 1 then
    return
end
getgenv().__aurion_remote_spy_watcher = 1
local callbacks_seen = {}
local attached = {}
getgenv().__aurion_remote_spy_callbacks = callbacks_seen
local function attach_event(inst, signalName, method)
    local ok, sig = pcall(function() return inst[signalName] end)
    if not ok or sig == nil then return end
    pcall(function()
        sig:Connect(function(...)
            pcall(__aurion_remote_spy_incoming, inst, method, ...)
        end)
    end)
end
local function attach_callback(inst, method)
    local ok, cb = pcall(getcallbackvalue, inst, method)
    if not ok or typeof(cb) ~= "function" then return end
    local key = tostring(inst) .. ":" .. method
    if callbacks_seen[key] then return end
    callbacks_seen[key] = true
    local wrapped = function(...)
        local blocked = false
        pcall(function()
            blocked = __aurion_remote_spy_incoming(inst, method, ...)
        end)
        if blocked then
            return nil
        end
        return cb(...)
    end
    pcall(setcallbackvalue, inst, method, wrapped)
end
local function attach(inst)
    if attached[inst] ~= nil then return end
    local cls = inst.ClassName
    if cls == "RemoteEvent" or cls == "UnreliableRemoteEvent" then
        attached[inst] = true
        attach_event(inst, "OnClientEvent", "OnClientEvent")
    elseif cls == "BindableEvent" then
        attached[inst] = true
        attach_event(inst, "Event", "Event")
    elseif cls == "RemoteFunction" then
        attached[inst] = true
        attach_callback(inst, "OnClientInvoke")
    elseif cls == "BindableFunction" then
        attached[inst] = true
        attach_callback(inst, "OnInvoke")
    end
end
local list = nil
local ok = pcall(function()
    if game.QueryDescendants then
        list = game:QueryDescendants("RemoteEvent, RemoteFunction, UnreliableRemoteEvent, BindableEvent, BindableFunction")
    else
        list = game:GetDescendants()
    end
end)
if not ok or type(list) ~= "table" then
    local ok2, all = pcall(function() return game:GetDescendants() end)
    if ok2 then list = all end
end
if type(list) == "table" then
    for _, inst in ipairs(list) do
        if typeof(inst) == "Instance" then
            local cls = inst.ClassName
            if cls == "RemoteEvent" or cls == "UnreliableRemoteEvent" or cls == "BindableEvent" or
                cls == "RemoteFunction" or cls == "BindableFunction" then
                pcall(attach, inst)
                if cls == "RemoteFunction" or cls == "BindableFunction" then
                    pcall(function()
                        task.delay(0.25, function() pcall(attach, inst) end)
                    end)
                end
            end
        end
    end
end
pcall(function()
    game.DescendantAdded:Connect(function(inst)
        local cls = inst.ClassName
        if cls == "RemoteEvent" or cls == "UnreliableRemoteEvent" or cls == "BindableEvent" or
            cls == "RemoteFunction" or cls == "BindableFunction" then
            pcall(attach, inst)
            if cls == "RemoteFunction" or cls == "BindableFunction" then
                pcall(function()
                    task.delay(0.25, function() pcall(attach, inst) end)
                end)
            end
        end
    end)
end)
